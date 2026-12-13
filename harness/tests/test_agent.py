"""Test the agent protocol against a local /bin/sh that stands in for the guest."""

import os
import socket
import subprocess
import tempfile
import threading
import unittest
from pathlib import Path

from mxh.agent import Agent


class FakeSerialPort:
    """A UNIX socket server that connects each client to one persistent shell.

    QEMU keeps a serial port and the guest shell when a client disconnects;
    this class does the same.
    """

    def __init__(self, path: Path):
        self.shell = subprocess.Popen(["/bin/sh"], stdin=subprocess.PIPE,
                                      stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.server.bind(str(path))
        self.server.listen(1)
        self.client = None
        threading.Thread(target=self._accept, daemon=True).start()
        threading.Thread(target=self._from_shell, daemon=True).start()

    def _accept(self):
        while True:
            try:
                conn, _ = self.server.accept()
            except OSError:
                return
            if self.client:
                self.client.close()
            self.client = conn
            threading.Thread(target=self._to_shell, args=(conn,), daemon=True).start()

    def _to_shell(self, conn):
        while data := conn.recv(4096):
            self.shell.stdin.write(data)
            self.shell.stdin.flush()

    def _from_shell(self):
        while data := os.read(self.shell.stdout.fileno(), 4096):
            if self.client:  # Like QEMU, drop output when no client connects.
                try:
                    self.client.sendall(data)
                except OSError:
                    pass

    def close(self):
        if self.client:
            self.client.close()
        self.server.close()
        self.shell.kill()
        self.shell.wait()


class AgentTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        path = Path(self.tmp.name, "agent.sock")
        self.port = FakeSerialPort(path)
        self.agent = Agent(path, Path(self.tmp.name, "agent.lock"))

    def tearDown(self):
        self.port.close()
        self.tmp.cleanup()

    def test_output_and_status(self):
        result = self.agent.run("echo hello; echo err >&2; exit 7", timeout=10)
        self.assertEqual(result.status, 7)
        self.assertEqual(result.output, "hello\nerr")

    def test_quotes_and_here_documents(self):
        command = "cat <<'X'\n$HOME 'a' \"b\" `c`\nX"
        self.assertEqual(self.agent.run(command, timeout=10).output, "$HOME 'a' \"b\" `c`")

    def test_long_command(self):
        command = "echo " + "x" * 5000
        self.assertEqual(self.agent.run(command, timeout=10).output, "x" * 5000)

    def test_streaming(self):
        lines = []
        self.agent.run("echo a; echo b", timeout=10, on_output=lines.append)
        self.assertEqual(lines, ["a\n", "b\n"])

    def test_guest_timeout_kills_command(self):
        result = self.agent.run("sleep 30", timeout=1)
        self.assertEqual(result.status, 137)

    def test_ping(self):
        self.assertTrue(self.agent.ping())

    def test_recovers_from_open_here_document(self):
        # An interrupted earlier command can leave a here document open.
        with socket.socket(socket.AF_UNIX) as sock:
            sock.connect(str(self.agent.socket_path))
            sock.sendall(b"cat > /dev/null <<'__MXH_EOF__'\npartial\n")
        self.assertEqual(self.agent.run("echo ok", timeout=10).output, "ok")


if __name__ == "__main__":
    unittest.main()
