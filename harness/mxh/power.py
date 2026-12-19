"""Control of a network power switch (TP-Link Kasa smart plug).

A real computer that runs MINIX-CS can stop and not answer. The JetKVM
cannot turn the power of the computer off and on, so the computer gets its
power through a Kasa smart plug (for example an HS103). This module
controls the plug through its local protocol on TCP port 9999.

The protocol: each message is JSON, encrypted with the "autokey" XOR
cipher (initial key 171). On TCP, a 4-byte big-endian length comes before
the message. On UDP (discovery), there is no length.

Plugs with the newer KLAP firmware do not answer on port 9999. This module
does not support them, because KLAP needs AES, and the harness uses only
the Python standard library.

The address of the plug is local to the network of the user. It is not in
the repository: give it in MXH_POWER_HOST or with --host.
"""

import json
import os
import socket
import struct
import time

from .config import HarnessError

PORT = 9999
TIMEOUT = 5.0
RETRIES = 3
INITIAL_KEY = 171

SYSINFO = {"system": {"get_sysinfo": {}}}


def encrypt(plain: bytes) -> bytes:
    key = INITIAL_KEY
    out = bytearray()
    for b in plain:
        key ^= b
        out.append(key)
    return bytes(out)


def decrypt(cipher: bytes) -> bytes:
    key = INITIAL_KEY
    out = bytearray()
    for b in cipher:
        out.append(key ^ b)
        key = b
    return bytes(out)


def _recv_exact(sock: socket.socket, size: int) -> bytes:
    data = bytearray()
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise ConnectionError("the plug closed the connection")
        data += chunk
    return bytes(data)


def host_from_env(host: str | None) -> str:
    host = host or os.environ.get("MXH_POWER_HOST", "")
    if not host:
        raise HarnessError("give the address of the plug in MXH_POWER_HOST or with --host "
                           "(use 'mxh power discover' to find it)")
    return host


class Plug:
    """A Kasa smart plug with one relay."""

    def __init__(self, host: str, port: int = PORT, timeout: float = TIMEOUT):
        self.host = host
        self.port = port
        self.timeout = timeout

    def _query_once(self, request: dict) -> dict:
        payload = encrypt(json.dumps(request).encode())
        with socket.create_connection((self.host, self.port), timeout=self.timeout) as sock:
            sock.sendall(struct.pack(">I", len(payload)) + payload)
            (size,) = struct.unpack(">I", _recv_exact(sock, 4))
            return json.loads(decrypt(_recv_exact(sock, size)))

    def query(self, request: dict) -> dict:
        """Send a request and return the reply. Try again after a network error."""
        last = None
        for attempt in range(RETRIES):
            try:
                return self._query_once(request)
            except ConnectionRefusedError as e:
                # A refused connection does not change on a retry.
                raise HarnessError(
                    f"the plug {self.host} refused a connection on port {self.port}; "
                    "if its firmware uses KLAP, mxh cannot control it") from e
            except (OSError, ValueError) as e:
                last = e
                time.sleep(0.5 * (attempt + 1))
        raise HarnessError(f"no reply from the plug {self.host}:{self.port}: {last}")

    def sysinfo(self) -> dict:
        return self.query(SYSINFO)["system"]["get_sysinfo"]

    def is_on(self) -> bool:
        return bool(self.sysinfo()["relay_state"])

    def set(self, on: bool) -> None:
        reply = self.query({"system": {"set_relay_state": {"state": int(on)}}})
        err = reply["system"]["set_relay_state"].get("err_code", 0)
        if err:
            raise HarnessError(f"the plug {self.host} gave the error code {err}")
        if self.is_on() != on:
            raise HarnessError(f"the plug {self.host} did not turn {'on' if on else 'off'}")

    def cycle(self, off_time: float) -> None:
        """Turn the power off, wait, and turn it on again."""
        self.set(False)
        time.sleep(off_time)
        self.set(True)


def discover(timeout: float = 3.0, address: str = "255.255.255.255",
             port: int = PORT) -> list[tuple[str, dict]]:
    """Send a broadcast and return (address, sysinfo) for each plug that replies."""
    found = {}
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        sock.settimeout(0.5)
        sock.sendto(encrypt(json.dumps(SYSINFO).encode()), (address, port))
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            try:
                data, (host, _) = sock.recvfrom(4096)
            except socket.timeout:
                continue
            try:
                found[host] = json.loads(decrypt(data))["system"]["get_sysinfo"]
            except (ValueError, KeyError):
                continue
    return sorted(found.items())
