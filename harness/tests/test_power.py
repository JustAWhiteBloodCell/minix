"""Tests of 'mxh power': the Kasa protocol against a simulated plug on localhost."""

import json
import socket
import socketserver
import struct
import threading
import unittest
from unittest import mock

from mxh import power
from mxh.config import HarnessError


class FakePlug(socketserver.ThreadingTCPServer):
    """A plug that keeps a relay state and answers the Kasa TCP protocol."""

    allow_reuse_address = True
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), FakePlugHandler)
        self.relay_state = 0
        self.requests = []
        self.ignore_set = False


class FakePlugHandler(socketserver.BaseRequestHandler):
    def handle(self):
        (size,) = struct.unpack(">I", power._recv_exact(self.request, 4))
        req = json.loads(power.decrypt(power._recv_exact(self.request, size)))
        self.server.requests.append(req)
        system = req["system"]
        if "set_relay_state" in system:
            if not self.server.ignore_set:
                self.server.relay_state = system["set_relay_state"]["state"]
            reply = {"system": {"set_relay_state": {"err_code": 0}}}
        else:
            reply = {"system": {"get_sysinfo": {
                "model": "HS103(US)", "alias": "nuc", "relay_state": self.server.relay_state,
                "err_code": 0}}}
        data = power.encrypt(json.dumps(reply).encode())
        self.request.sendall(struct.pack(">I", len(data)) + data)


class CipherTest(unittest.TestCase):
    def test_round_trip(self):
        text = json.dumps(power.SYSINFO).encode()
        self.assertEqual(power.decrypt(power.encrypt(text)), text)

    def test_known_value(self):
        # The first byte is the plain byte XOR 171; each next byte uses the
        # previous cipher byte as the key.
        self.assertEqual(power.encrypt(b"{}"), bytes([0x7b ^ 171, 0x7b ^ 171 ^ 0x7d]))


class PlugTest(unittest.TestCase):
    def setUp(self):
        self.server = FakePlug()
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.plug = power.Plug("127.0.0.1", self.server.server_address[1], timeout=2)

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()

    def test_on_off(self):
        self.assertFalse(self.plug.is_on())
        self.plug.set(True)
        self.assertTrue(self.plug.is_on())
        self.plug.set(False)
        self.assertFalse(self.plug.is_on())

    def test_cycle_turns_off_then_on(self):
        self.server.relay_state = 1
        with mock.patch.object(power.time, "sleep") as sleep:
            self.plug.cycle(7)
        sleep.assert_called_once_with(7)
        sets = [r["system"]["set_relay_state"]["state"] for r in self.server.requests
                if "set_relay_state" in r["system"]]
        self.assertEqual(sets, [0, 1])
        self.assertTrue(self.plug.is_on())

    def test_state_that_does_not_change_is_an_error(self):
        self.server.ignore_set = True
        with self.assertRaises(HarnessError):
            self.plug.set(True)

    def test_sysinfo(self):
        self.assertEqual(self.plug.sysinfo()["model"], "HS103(US)")


class ErrorTest(unittest.TestCase):
    def free_port(self):
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            return s.getsockname()[1]

    def test_refused_connection_tells_about_klap(self):
        plug = power.Plug("127.0.0.1", self.free_port(), timeout=1)
        with self.assertRaisesRegex(HarnessError, "KLAP"):
            plug.is_on()

    def test_no_host(self):
        with mock.patch.dict(power.os.environ, {}, clear=True):
            with self.assertRaisesRegex(HarnessError, "MXH_POWER_HOST"):
                power.host_from_env(None)

    def test_host_from_env(self):
        with mock.patch.dict(power.os.environ, {"MXH_POWER_HOST": "plug.lan"}):
            self.assertEqual(power.host_from_env(None), "plug.lan")
            self.assertEqual(power.host_from_env("other"), "other")


class DiscoverTest(unittest.TestCase):
    def test_reply_from_plug(self):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as fake:
            fake.bind(("127.0.0.1", 0))
            port = fake.getsockname()[1]

            def answer():
                data, addr = fake.recvfrom(4096)
                self.assertEqual(json.loads(power.decrypt(data)), power.SYSINFO)
                reply = {"system": {"get_sysinfo": {"model": "HS103(US)", "relay_state": 1}}}
                fake.sendto(power.encrypt(json.dumps(reply).encode()), addr)

            t = threading.Thread(target=answer)
            t.start()
            found = power.discover(timeout=1, address="127.0.0.1", port=port)
            t.join()
        self.assertEqual(found, [("127.0.0.1", {"model": "HS103(US)", "relay_state": 1})])


if __name__ == "__main__":
    unittest.main()
