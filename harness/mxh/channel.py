"""Byte channels to a guest: QEMU serial ports and the QMP monitor, on UNIX sockets."""

import json
import re
import socket
import time
from pathlib import Path

from .config import HarnessError

# The guest serial driver keeps 1 KiB of input. Send in small pieces and let
# the guest read them, so that it does not drop bytes.
_CHUNK = 128
_CHUNK_PAUSE = 0.01


class SerialChannel:
    """One client connection to a QEMU serial port socket."""

    def __init__(self, path: Path, connect_timeout: float = 10.0):
        self.buffer = b""
        deadline = time.monotonic() + connect_timeout
        while True:
            try:
                self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                self.sock.connect(str(path))
                return
            except (FileNotFoundError, ConnectionRefusedError):
                self.sock.close()
                if time.monotonic() > deadline:
                    raise HarnessError(f"cannot connect to {path}") from None
                time.sleep(0.1)

    def close(self) -> None:
        self.sock.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def send(self, data: str | bytes) -> None:
        if isinstance(data, str):
            data = data.encode()
        for start in range(0, len(data), _CHUNK):
            self.sock.sendall(data[start:start + _CHUNK])
            if len(data) > _CHUNK:
                time.sleep(_CHUNK_PAUSE)

    def read_some(self, timeout: float) -> bytes:
        """Read the bytes that arrive in the timeout. Return b'' if none arrive."""
        self.sock.settimeout(max(timeout, 0.001))
        try:
            data = self.sock.recv(65536)
        except TimeoutError:
            return b""
        if not data:
            raise HarnessError("the guest closed the serial connection")
        return data

    def expect(self, pattern: bytes, timeout: float, on_data=None) -> re.Match:
        """Read until the buffer matches the pattern. Consume the buffer up to the match end.

        on_data, if given, receives each piece of data that the channel reads.
        """
        regex = re.compile(pattern, re.MULTILINE)
        deadline = time.monotonic() + timeout
        while True:
            match = regex.search(self.buffer)
            if match:
                self.buffer = self.buffer[match.end():]
                return match
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(f"no match for {pattern!r} after {timeout:.0f} s")
            data = self.read_some(min(remaining, 0.5))
            if data:
                if on_data:
                    on_data(data)
                self.buffer += data

    def drain(self, quiet: float = 0.3) -> None:
        """Discard input until the guest sends nothing for the quiet time."""
        while self.read_some(quiet):
            pass
        self.buffer = b""


class Qmp:
    """A minimal client for the QEMU Machine Protocol."""

    def __init__(self, path: Path, timeout: float = 10.0):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(timeout)
        try:
            self.sock.connect(str(path))
        except OSError as err:
            raise HarnessError(f"cannot connect to QMP socket {path}: {err}") from None
        self.reader = self.sock.makefile("rb")
        self._read()  # greeting
        self.execute("qmp_capabilities")

    def _read(self) -> dict:
        while True:
            line = self.reader.readline()
            if not line:
                raise HarnessError("QMP connection closed")
            msg = json.loads(line)
            if "event" not in msg:
                return msg

    def execute(self, command: str, **arguments):
        msg = {"execute": command}
        if arguments:
            msg["arguments"] = arguments
        self.sock.sendall(json.dumps(msg).encode() + b"\n")
        reply = self._read()
        if "error" in reply:
            raise HarnessError(f"QMP {command}: {reply['error'].get('desc')}")
        return reply.get("return")

    def close(self) -> None:
        self.reader.close()
        self.sock.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
