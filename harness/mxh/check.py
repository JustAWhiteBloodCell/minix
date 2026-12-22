"""Run test suites in parallel, each on its own new node.

A check is a list of jobs. A job is one suite, or one test of the posix
suite, on one node. The harness makes each node new from a build, starts it,
runs the job and then destroys the node. The posix tests share nodes: a node
that passed a posix test runs the next posix test without a new start. A node
of a job that failed stays (stopped), so that 'mxh up NODE' or 'mxh inspect'
can examine it, and its worker takes no more jobs.

The jobs run at the same time, as many as there are nodes in the pool. Each
free node takes the next job from one queue. The check records the time of
each job and starts the jobs that took the most time first in the next check.
"""

import json
import queue
import re
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path

from . import capture, suites
from .config import Config, HarnessError
from .node import Node

FIRST_POOL_NODE = 4  # node1 to node3 are for the work of the user

# The suites that 'mxh check' runs when the command gives no suites.
DEFAULT_SUITES = ["smoke", "threads", "regress", "dtrace", "apic"]

# The posix tests in the order of minix/tests/run.
_POSIX_LIST = re.compile(r'^alltests="(.*?)"', re.S | re.M)


# The time of a job that did not run before, in seconds.
UNKNOWN_TIME = 60.0


@dataclass
class Job:
    suite: str
    only: str | None = None          # posix: the test of this job
    node: str = ""
    status: int | None = None        # None: the job did not finish
    passed: int = 0
    failed: list[str] = field(default_factory=list)
    seconds: float = 0.0             # the time of the suite, without the start
    log: Path | None = None
    error: str = ""

    @property
    def name(self) -> str:
        return f"{self.suite} {self.only}" if self.only else self.suite

    @property
    def shares_node(self) -> bool:
        return self.only is not None


def posix_tests(cfg: Config) -> list[str]:
    """Return the names of the posix tests, from the script that runs them."""
    text = (cfg.repo / "minix" / "tests" / "run").read_text()
    match = _POSIX_LIST.search(text)
    if not match:
        raise HarnessError("cannot find 'alltests' in minix/tests/run")
    return match.group(1).replace("\\", " ").split()


def times_file(cfg: Config) -> Path:
    return cfg.state / "results" / "check-times.json"


def load_times(cfg: Config) -> dict[str, float]:
    try:
        return json.loads(times_file(cfg).read_text())
    except (OSError, ValueError):
        return {}


def save_times(cfg: Config, jobs: list["Job"]) -> None:
    """Record the time of each job that passed, for the order of the next check."""
    times = load_times(cfg)
    times.update({job.name: round(job.seconds, 1) for job in jobs if job.status == 0})
    path = times_file(cfg)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(times, indent=1, sort_keys=True) + "\n")


def make_jobs(cfg: Config, names: list[str], times: dict[str, float]) -> list[Job]:
    """Make the jobs of the suites, the jobs that take the most time first."""
    jobs = []
    for suite in names:
        if suite not in suites.SUITES or suite in suites.HOST_SUITES:
            raise HarnessError(f"'{suite}' is not a suite of a node")
        if suite == "posix":
            jobs += [Job("posix", test) for test in posix_tests(cfg)]
        else:
            jobs.append(Job(suite))
    # A stable sort: jobs with the same time keep the order of the suites.
    jobs.sort(key=lambda job: -times.get(job.name, UNKNOWN_TIME))
    return jobs


def count_results(log: Path) -> tuple[int, list[str]]:
    """Return the PASS lines and the FAIL lines of a suite log."""
    passed, failed = 0, []
    for line in log.read_text(errors="replace").splitlines():
        if line.startswith("PASS"):
            passed += 1
        elif line.startswith("FAIL"):
            failed.append(line)
    return passed, failed


class Runner:
    def __init__(self, cfg: Config, build_name: str | None, cpus: int | None,
                 memory_mb: int | None, pool: list[str],
                 boot_opts: list[str] | None = None):
        self.cfg = cfg
        self.build_name = build_name
        self.cpus = cpus
        self.memory_mb = memory_mb
        self.pool = pool
        self.boot_opts = boot_opts or []
        # QEMU gets a free host port for SSH: one launch at a time, so that
        # two nodes do not get the same port.
        self.launch_lock = threading.Lock()
        self.print_lock = threading.Lock()

    def say(self, text: str) -> None:
        with self.print_lock:
            print(text, flush=True)

    def new_node(self, node: Node) -> None:
        """Make the node new from the build and start it."""
        if node.exists():
            node.destroy()
        node.create(self.build_name)
        node.set_cpus(self.cpus)
        node.set_memory_mb(self.memory_mb)
        node.set_boot_opts(self.boot_opts)
        with self.launch_lock:
            node.start(wait=False)
        node.wait_ready()

    def run_job(self, job: Job, node: Node, warm: bool) -> bool:
        """Run a job. Return True if the node runs and can take the next posix test.

        warm: the node runs, and it passed the posix test before this one.
        """
        job.node = node.name
        try:
            if not (warm and job.shares_node):
                self.new_node(node)
            start = time.monotonic()
            job.status, job.log = suites.run_tests(self.cfg, node, job.suite, job.only,
                                                   echo=False)
            job.seconds = time.monotonic() - start
            job.passed, job.failed = count_results(job.log)
        except TimeoutError as err:
            job.error = f"{err}; {capture.capture_on_failure(node, f'check {job.name}: {err}')}"
        except (HarnessError, OSError) as err:
            job.error = str(err)
        if job.status != 0:
            node.machine.stop(force=True)
            self.say(f"  {job.name:24} FAILED {job.seconds:6.0f} s  {node.name}"
                     + (f"  {job.error}" if job.error else ""))
            return False
        if not job.shares_node:
            node.destroy()
        self.say(f"  {job.name:24} ok     {job.seconds:6.0f} s  {node.name}")
        return job.shares_node

    def run(self, jobs: list[Job]) -> None:
        todo: queue.Queue[Job] = queue.Queue()
        for job in jobs:
            todo.put(job)

        def worker(name: str) -> None:
            node = Node(self.cfg, name)
            warm = False
            while True:
                try:
                    job = todo.get_nowait()
                except queue.Empty:
                    break
                warm = self.run_job(job, node, warm)
                if job.status != 0:
                    return      # keep the node of the failed job for an examination
            if warm:
                node.destroy()

        threads = [threading.Thread(target=worker, args=(name,), daemon=True)
                   for name in self.pool[:len(jobs)]]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()


def _result(job: Job) -> str:
    if job.status == 0:
        return "ok"
    if job.status is None and not job.error:
        return "did not run"
    return job.error or f"exit status {job.status}"


def report(jobs: list[Job], seconds: float) -> str:
    """Show one line for each suite. The posix tests have one line together."""
    lines = [f"{'suite':10} {'pass':>5} {'fail':>5} {'time':>7}  result"]
    posix = [job for job in jobs if job.shares_node]
    for job in jobs:
        if not job.shares_node:
            lines.append(f"{job.suite:10} {job.passed:5} {len(job.failed):5} "
                         f"{job.seconds:6.0f}s  {_result(job)}")
    if posix:
        bad = [job for job in posix if job.status != 0]
        result = "ok" if not bad else "not ok: " + " ".join(job.only for job in bad)
        lines.append(f"{'posix':10} {len(posix) - len(bad):5} {len(bad):5} "
                     f"{sum(job.seconds for job in posix):6.0f}s  {result}")
    for job in jobs:
        for line in job.failed:
            lines.append(f"{job.name}: {line}")
        if job.status != 0:
            lines.append(f"{job.name}: {_result(job)}; node {job.node or '-'}"
                         + (f", log {job.log}" if job.log else ""))
    total = sum(job.seconds for job in jobs)
    lines.append(f"wall time {seconds:.0f} s; the suites took {total:.0f} s together")
    return "\n".join(lines)
