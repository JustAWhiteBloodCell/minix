"""Builds of all worktrees take turns: one build at a time, in order.

Each build uses all CPUs. Builds that run at the same time finish later than
builds that run one after the other, and the second build can use what the
first one put in the build cache.

A build that wants a turn makes a ticket: a file in <cache>/turns, with a
name that starts with the time. It holds a lock on its ticket until it ends.
Its turn starts when no older ticket is locked. The kernel removes the lock
of a process that ends in any way, thus a dead build does not stop the others.
"""

import contextlib
import fcntl
import os
import time
from pathlib import Path

from .config import Config


def _wait_for(ticket: Path) -> None:
    """Return when the owner of ticket has ended its turn."""
    try:
        f = open(ticket)
    except FileNotFoundError:
        return
    with f:
        try:
            fcntl.flock(f, fcntl.LOCK_SH | fcntl.LOCK_NB)
        except BlockingIOError:
            print(f"mxh: waiting for a different build: {f.read().strip()}", flush=True)
            fcntl.flock(f, fcntl.LOCK_SH)
    ticket.unlink(missing_ok=True)


@contextlib.contextmanager
def build_turn(cfg: Config, what: str):
    """Wait until all builds that asked earlier are complete, then hold the turn.

    MXH_NO_WAIT=1 starts at once."""
    if os.environ.get("MXH_NO_WAIT"):
        yield
        return
    directory = cfg.cache / "turns"
    directory.mkdir(parents=True, exist_ok=True)
    # The file gets its name after it is locked: other builds delete tickets
    # that have no lock.
    temp = directory / f"new-{os.getpid()}-{time.time_ns()}"
    with open(temp, "w") as f:
        fcntl.flock(f, fcntl.LOCK_EX)
        f.write(f"{what} in {cfg.repo} (process {os.getpid()}, "
                f"since {time.strftime('%H:%M')})\n")
        f.flush()
        ticket = directory / f"{time.time_ns():020d}-{os.getpid()}"
        temp.rename(ticket)
        try:
            for other in sorted(directory.glob("[0-9]*")):
                if other.name < ticket.name:
                    _wait_for(other)
            yield
        finally:
            ticket.unlink(missing_ok=True)
