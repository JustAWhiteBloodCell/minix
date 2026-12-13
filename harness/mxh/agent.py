"""Run shell commands in a guest through the agent serial port.

The guest runs a root shell on its second serial port (tty01); see
harness/guest/rc.local. The host sends each command as a script in a here
document and frames the output with markers that contain a random nonce:

    MXH_BEGIN_<nonce>
    <output of the command, stdout and stderr together>
    MXH_END_<nonce> <exit status>

The shell does not echo input, but the framing also works if it does: an echo
of the command line does not match the marker patterns.
"""

import contextlib
import fcntl
import re
import secrets
import time
from dataclasses import dataclass
from pathlib import Path

from .channel import SerialChannel
from .config import HarnessError

HEREDOC_END = "__MXH_EOF__"
TIMEOUT_STATUS = 137  # 128 + SIGKILL, from the guest watchdog


@dataclass
class Result:
    status: int
    output: str
    seconds: float

    @property
    def ok(self) -> bool:
        return self.status == 0


@contextlib.contextmanager
def _locked(lock_path: Path, timeout: float):
    with open(lock_path, "a") as lock:
        deadline = time.monotonic() + timeout
        while True:
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except BlockingIOError:
                if time.monotonic() > deadline:
                    raise HarnessError("another mxh command uses the agent of this node") from None
                time.sleep(0.1)
        try:
            yield
        finally:
            fcntl.flock(lock, fcntl.LOCK_UN)


class Agent:
    def __init__(self, socket_path: Path, lock_path: Path):
        self.socket_path = socket_path
        self.lock_path = lock_path

    def run(self, command: str, timeout: float = 600.0, on_output=None) -> Result:
        """Run a command with /bin/sh in the guest.

        timeout: the guest kills the command after this many seconds (0: no limit).
        on_output: if given, receives the output text line by line while it arrives.
        """
        if HEREDOC_END in command.splitlines():
            raise HarnessError(f"the command must not contain the line {HEREDOC_END}")
        nonce = secrets.token_hex(6)
        script = f"/tmp/mxh.{nonce}.sh"
        if timeout:
            # The watchdog sleeps in steps of one second and stops at most one
            # second after the command. In MINIX, sleep uses a select() slot of
            # VFS, so a long orphan sleep holds a slot for the full timeout.
            launch = (f"sh {script} </dev/null 2>&1 & p=$!; "
                      f"(n=0; while [ $n -lt {int(timeout)} ] && kill -0 $p; "
                      f"do sleep 1; n=$((n+1)); done; "
                      f"[ $n -ge {int(timeout)} ] && kill -9 $p) >/dev/null 2>&1 & "
                      f"wait $p; r=$?")
        else:
            launch = f"sh {script} </dev/null 2>&1; r=$?"
        payload = (
            # Close a here document that an earlier, interrupted command left open.
            f"{HEREDOC_END}\n"
            f"cat > {script} <<'{HEREDOC_END}'\n{command}\n{HEREDOC_END}\n"
            f"echo MXH_BEGIN_{nonce}; {launch}; rm -f {script}; echo MXH_END_{nonce} $r\n"
        )
        begin = rf"^MXH_BEGIN_{nonce}\r?\n".encode()
        end = re.compile(rf"^MXH_END_{nonce} (\d+)\r?$".encode(), re.MULTILINE)
        host_limit = timeout + 30 if timeout else None

        with _locked(self.lock_path, timeout=host_limit or 3600), \
                SerialChannel(self.socket_path) as chan:
            started = time.monotonic()
            chan.send(payload)
            chan.expect(begin, timeout=30)
            lines: list[bytes] = []
            while True:
                while b"\n" in chan.buffer:
                    line, chan.buffer = chan.buffer.split(b"\n", 1)
                    match = end.match(line)
                    if match:
                        status = int(match.group(1))
                        output = b"\n".join(lines).decode(errors="replace")
                        return Result(status, output, time.monotonic() - started)
                    line = line.rstrip(b"\r")
                    lines.append(line)
                    if on_output:
                        on_output(line.decode(errors="replace") + "\n")
                if host_limit and time.monotonic() - started > host_limit:
                    raise HarnessError(f"the guest did not answer in {host_limit:.0f} s")
                chan.buffer += chan.read_some(0.5)

    def ping(self, timeout: float = 5.0) -> bool:
        """Return True if the agent runs a command in the timeout."""
        try:
            with _locked(self.lock_path, timeout), SerialChannel(self.socket_path, 1) as chan:
                nonce = secrets.token_hex(6)
                chan.send(f"{HEREDOC_END}\necho MXH_PING_{nonce}\n")
                chan.expect(rf"^MXH_PING_{nonce}\r?$".encode(), timeout)
                return True
        except (TimeoutError, HarnessError, OSError):
            return False
