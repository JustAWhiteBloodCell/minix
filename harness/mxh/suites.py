"""Test suites and benchmarks that run on a node.

Each run writes a log or a JSON result below <state>/results or
<state>/bench, with the build snapshot and git revision of the node.
"""

import collections
import datetime
import dataclasses
import functools
import hashlib
import http.server
import json
import os
import platform
import re
import shutil
import socket
import statistics
import struct
import secrets
import select
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import urllib.parse
from pathlib import Path

from . import agent, aml, amd64, build, freebsd, packages, ports, prebuilt, qemu
from . import httpserve as netboot_serve
from .channel import Qmp
from .config import Config, HarnessError
from .node import FB_DISPLAY_ID, SHARE_MOUNTPOINT, Node, kvm_available


def _stamp() -> str:
    return datetime.datetime.now().strftime("%Y%m%d-%H%M%S")


# --- Tests ------------------------------------------------------------------

def _smoke(node: Node, log) -> int:
    """Check the harness and the basic tools of the guest. Return the number of failures."""
    # (title, command, expected exit status)
    checks = [
        ("kernel version", "uname -a", 0),
        ("file systems are mounted", "df /usr /home", 0),
        ("C compiler makes a working program",
         "cd /tmp && printf 'int main(void){return 42;}\\n' > mxh_t.c && "
         "cc -o mxh_t mxh_t.c && { ./mxh_t; test $? -eq 42; }", 0),
        ("exit status comes back to the host", "exit 3", 3),
        ("commands do not get the empty prompts of the agent shell",
         "! env | grep '^PS[12]='", 0),
        ("the random driver gives bytes",
         "dd if=/dev/urandom of=/dev/null bs=32 count=1", 0),
        # The root file system is small (256 MB) and has /tmp: the regress
        # suite links its programs there. Large programs go to /usr.
        ("the root file system has 20 MB free",
         "df -k / | awk 'NR == 2 { print $4 }' | "
         "{ read n; echo \"$n KB free\"; test \"$n\" -ge 20480; }", 0),
        # The fbsd suite puts the FreeBSD run time in /usr/compat/freebsd
        # (approximately 300 MB with its archive), and the X11 sets also
        # go to /usr.
        ("/usr has 768 MB free",
         "df -k /usr | awk 'NR == 2 { print $4 }' | "
         "{ read n; echo \"$n KB free\"; test \"$n\" -ge 786432; }", 0),
    ]
    failures = 0
    for title, command, expected in checks:
        result = node.run(command, timeout=120)
        passed = result.status == expected
        failures += not passed
        log(f"{'PASS' if passed else 'FAIL'}  {title}\n{result.output}\n")

    with tempfile.TemporaryDirectory() as tmp:
        payload = Path(tmp, "mxh_payload")
        payload.mkdir()
        (payload / "data.bin").write_bytes(bytes(range(256)) * 4096)
        node.push([payload], "/tmp")
        # The guest changes the file, so that the check sees a real round trip.
        # Do not append a file to itself: cat then reads its own output forever.
        node.run_checked("cd /tmp/mxh_payload && cp data.bin copy.bin && "
                         "cat copy.bin >> data.bin && rm copy.bin")
        node.pull(["/tmp/mxh_payload"], Path(tmp, "back"))
        node.run_checked("rm -rf /tmp/mxh_payload")
        data = Path(tmp, "back", "mxh_payload", "data.bin").read_bytes()
        passed = data == (bytes(range(256)) * 4096) * 2
        failures += not passed
        log(f"{'PASS' if passed else 'FAIL'}  file transfer, host to guest and back "
            f"({len(data)} bytes)\n")

    # /etc/rc writes the saved seed to /dev/random. If the write fails, the
    # random driver can stay without a seed: then /dev/urandom gives EAGAIN,
    # and arc4random(3) gives the same numbers in the parent and the child of
    # fork(2). The boot messages of /etc/rc go to the console.
    boot = node.machine.console_log.read_text(errors="replace")
    errors = [line for line in boot.splitlines() if "Input/output error" in line]
    passed = not errors
    failures += not passed
    log(f"{'PASS' if passed else 'FAIL'}  the boot scripts have no I/O errors\n"
        + "".join(f"{line}\n" for line in errors))

    failures += _smoke_services(node, log)
    failures += _smoke_cancel(node, log)
    failures += _smoke_no_newline(node, log)
    failures += _smoke_uptime_format(node, log)
    failures += _smoke_date_jump(node, log)
    failures += _smoke_check_time_limit(node, log)
    failures += _smoke_machine(node, log)
    failures += _smoke_sleep_time(node.cfg, node, log)
    failures += _smoke_file_time(node.cfg, node, log)
    failures += _smoke_serial_input(node, log)
    failures += _smoke_input(node, log)
    failures += _smoke_evdev(node, log)
    failures += _smoke_framebuffer(node, log)
    if node.share() is not None:
        failures += _smoke_virtiofs(node, node.share(), log)
    return failures


def _smoke_services(node: Node, log) -> int:
    """Check that OpenRC started the services and the network at boot time."""
    # (title, command)
    checks = [
        ("rc-status shows the networking service as started",
         "rc-status -C default; "
         "rc-status -C default | grep -Eq '^ *networking +\\[ *started *\\]'"),
        ("no service of the boot and default runlevels is stopped or crashed",
         "s=$(rc-status -C boot; rc-status -C default); echo \"$s\"; "
         "! echo \"$s\" | grep -Eq 'stopped|crashed|failed'"),
        # The first network card uses QEMU user networking. Its DHCP server
        # gives the address 10.0.2.15. No command configured the interface:
        # the networking service started dhcpcd at boot time.
        ("em0 has an inet address from DHCP at boot time",
         "ifconfig em0; ifconfig em0 | grep -q 'inet 10\\.0\\.2\\.'"),
        ("the default route goes to the DHCP router",
         "route -n get default | grep -q 'gateway: 10\\.0\\.2\\.2'"),
    ]
    failures = 0
    for title, command in checks:
        result = node.run(command, timeout=60)
        passed = result.status == 0
        failures += not passed
        log(f"{'PASS' if passed else 'FAIL'}  {title}\n{result.output}\n")
    return failures


def _smoke_serial_input(node: Node, log) -> int:
    """Send much data to the agent while the guest does not read it.

    The agent shell sleeps, then copies the data to a file. While it sleeps,
    the buffers of the TTY driver become full. The serial port of QEMU has
    no flow control, so the driver must stop the reception of bytes until it
    has room again. If it reads bytes into a full buffer, it discards them.
    """
    nonce = secrets.token_hex(6)
    line = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ\n"
    data = line * 1024
    end = "__MXH_DATA__"
    text = (f"sleep 5\ncat > /tmp/mxh_serial <<'{end}'\n{data}{end}\n"
            f"echo MXH_SIZE_{nonce} $(wc -c < /tmp/mxh_serial); rm /tmp/mxh_serial\n")
    try:
        match = node.machine.agent().exchange(
            # The pattern ends with the newline: "$" also matches at the end
            # of a part of the line that has arrived.
            text, rf"^MXH_SIZE_{nonce} +(\d+)\r?\n".encode(), timeout=120)
        size = int(match.group(1))
        detail = f"{size} of {len(data)} bytes"
    except (HarnessError, TimeoutError) as err:
        size, detail = -1, f"no answer: {err}"
    passed = size == len(data)
    log(f"{'PASS' if passed else 'FAIL'}  the agent port gives all bytes to a slow "
        f"reader ({detail})\n")
    return not passed


def _smoke_no_newline(node: Node, log) -> int:
    """Check that the agent sees the end of a command whose output does not
    end with a newline. The end marker then comes on the same line as the
    last part of the output. Return the number of failures."""
    try:
        result = node.run("printf partial", timeout=20)
        ok = result.status == 0 and result.output == "partial"
        detail = repr(result.output)
    except HarnessError as error:
        ok, detail = False, str(error)
    log(f"{'PASS' if ok else 'FAIL'}  the agent ends a command whose output has no "
        f"newline at the end ({detail})\n")
    return not ok


def _smoke_uptime_format(node: Node, log) -> int:
    """Check the integer precision of the printf of the system services.

    The system services use the printf of libminc (sys/lib/libsa/
    subr_prf.c). procfs prints /proc/uptime with "%ld.%0.2ld". If the
    printf ignores the precision, an uptime of 12.05 s shows as "12.5". The
    check reads /proc/uptime for two seconds, so that it sees the
    hundredths from 00 to 99. Return the number of failures.
    """
    script = ("read u r < /proc/uptime; end=$((${u%%.*} + 2)); bad=; n=0; "
              "while :; do read u r < /proc/uptime; n=$((n + 1)); "
              "case $u in *.[0-9][0-9]) ;; *) bad=\"$bad $u\" ;; esac; "
              "[ ${u%%.*} -ge $end ] && break; done; echo \"reads $n bad$bad\"")
    fields = node.run_checked(script, timeout=60).output.split()
    ok = len(fields) == 3 and fields[0] == "reads" and fields[2] == "bad"
    log(f"{'PASS' if ok else 'FAIL'}  /proc/uptime gives two digits after the point "
        f"({' '.join(fields[:2] + fields[3:13])})\n")
    return not ok


def _smoke_sleep_time(cfg: Config, node: Node, log) -> int:
    """Check that relative time-outs do not end early.

    See harness/guest/tools/sleeptime.c. Return the number of failures.
    """
    tool = _guest_tool(cfg, node, "sleeptime")
    result = node.run(f"{tool} {SLEEP_REPEATS}", timeout=120)
    fields = result.output.split()
    ok = result.status == 0 and fields[-5:-4] == ["sleeptime"]
    log(f"{'PASS' if ok else 'FAIL'}  nanosleep, setitimer and _lwp_park do not end "
        f"before their time ({' '.join(fields[-4:]) if fields else 'no result'}: early "
        f"waits of each call, the worst in us)\n")
    if not ok:
        log(result.output + "\n")
    return not ok


def _smoke_file_time(cfg: Config, node: Node, log) -> int:
    """Check that a file gets the real time that the processes see.

    See harness/guest/tools/filetime.c. Return the number of failures.
    """
    tool = _guest_tool(cfg, node, "filetime")
    result = node.run(f"{tool} /tmp/mxh_filetime {FILE_TIME_REPEATS}", timeout=60)
    fields = result.output.split()
    ok = result.status == 0 and fields[-2:-1] == ["filetime"]
    log(f"{'PASS' if ok else 'FAIL'}  a file written just after the second changes gets "
        f"that second ({fields[-1] if fields else 'no result'} of {FILE_TIME_REPEATS} "
        f"writes get an earlier time)\n")
    if not ok:
        log(result.output + "\n")
    return not ok


def _smoke_machine(node: Node, log) -> int:
    """Check the names of the machine for the architecture of the build.

    uname -m and hw.machine_arch give the instruction set. The boot
    variable 'arch' gives the board family: 'i386' for all PC boards, also
    with the amd64 kernel, because the boot scripts start the PC drivers
    for it. Return the number of failures.
    """
    arch = build.manifest(node.snapshot()).get("arch", "i386")
    want = {"amd64": ["amd64", "x86_64", "i386"], "i386": ["i386", "i386", "i386"]}[arch]
    got = node.run_checked("uname -m; sysctl -n hw.machine_arch; sysenv arch").output.split()
    ok = got == want
    log(f"{'PASS' if ok else 'FAIL'}  the machine names fit the {arch} build (uname -m, "
        f"hw.machine_arch, sysenv arch: {' '.join(got)}; expected {' '.join(want)})\n")
    return not ok


def _smoke_date_jump(node: Node, log) -> int:
    """Set the real time one hour ahead in a command, then back.

    The agent (harness/guest/tools/mxhrun.c) must measure the time-out of
    the command with the monotonic time: a change of the real time must not
    stop the command. Return the number of failures.
    """
    script = ("set_date() { date $(date -r $(($(date +%s) + $1)) +%Y%m%d%H%M.%S) "
              ">/dev/null; }; set_date 3600 && sleep 3; set_date -3597; echo date-ok")
    result = node.run(script, timeout=10)
    ok = result.status == 0 and result.output.strip().endswith("date-ok")
    log(f"{'PASS' if ok else 'FAIL'}  a command that sets the real time ahead does not "
        f"reach its time-out (status {result.status})\n")
    return not ok


def _smoke_check_time_limit(node: Node, log) -> int:
    """Run a guest check that forks a busy child and does not end.

    At the time limit of the check, the child must stop with its parent:
    else it uses the CPU and VFS during the next checks. Return the number
    of failures.
    """
    command = "sh -c 'while :; do :; done' & sleep 300"
    result = _run_guest_check(node, "/tmp", command, seconds=3)
    left = node.run("ps ax | grep -c '[w]hile :; do'", timeout=30).output.split()
    ok = result.status == agent.TIMEOUT_STATUS and left[-1:] == ["0"]
    if left[-1:] != ["0"]:
        node.run("kill -9 $(ps ax | awk '/[w]hile :; do/ { print $1 }')", timeout=30)
    log(f"{'PASS' if ok else 'FAIL'}  a guest check and its children stop at the time "
        f"limit (status {result.status}, {left[-1:] or ['?']} children left)\n")
    return not ok


def _smoke_cancel(node: Node, log) -> int:
    """Stop an 'mxh exec' while its guest command runs, then run a command.

    The command of the stopped host process must stop, with the processes
    that it started, and the agent must run the next command. See
    harness/mxh/agent.py and harness/guest/tools/mxhrun.c.
    """
    mxh = node.cfg.repo / "harness" / "bin" / "mxh"
    host = subprocess.Popen([str(mxh), "exec", node.name, "--", "sleep 300 & sleep 300"],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(5)
    host.kill()
    host.wait()
    try:
        result = node.run("sleep 1; ps ax | grep -c '[s]leep 300'", timeout=60)
        left = result.output.strip().splitlines()[-1] if result.output.strip() else "?"
        passed = left == "0"
        detail = f"{left} processes of the stopped command are left"
    except (HarnessError, TimeoutError) as err:
        passed, detail = False, f"the next command did not run: {err}"
    log(f"{'PASS' if passed else 'FAIL'}  the agent stops the command of a stopped "
        f"host process ({detail})\n")
    return not passed


def _smoke_input(node: Node, log) -> int:
    """Send a key and a mouse movement, and read them from the input devices.

    Each device gives one struct input_event (20 bytes) for each event:
    page, code, value, flags, device ID and reserved bytes. A device has one
    reader at a time: when a program such as Xorg has it open, skip the check.
    """
    checks = [("keyboard", "kbdmux0", struct.pack("<HHiH", 0x07, 0xE1, 1, 0)),  # Left Shift down
              ("mouse", "sysmouse", struct.pack("<HHiH", 0x01, 0x30, 10, 0x04))]  # X + 10
    node.run(" ".join(f"rm -f /tmp/mxh_{dev} /tmp/mxh_{dev}.err; "
                      f"(dd if=/dev/{dev} of=/tmp/mxh_{dev} bs=20 count=1 "
                      f"2>/tmp/mxh_{dev}.err &) >/dev/null;" for _, dev, _ in checks)
             + " sleep 1")
    # Shift does not type a character on the consoles.
    for down in (True, False):
        node.send_input([{"type": "key", "data": {
            "down": down, "key": {"type": "qcode", "data": "shift"}}}])
    node.send_input([{"type": "rel", "data": {"axis": "x", "value": 10}}])

    failures = 0
    for title, dev, expected in checks:
        if "busy" in node.run(f"sleep 1; cat /tmp/mxh_{dev}.err").output:
            log(f"SKIP  input: {title}: /dev/{dev} is in use (by Xorg?)\n")
            continue
        result = node.run(f"od -An -tx1 /tmp/mxh_{dev}")
        try:
            got = bytes.fromhex(result.output)
        except ValueError:
            got = b""
        passed = got[:len(expected)] == expected
        failures += not passed
        log(f"{'PASS' if passed else 'FAIL'}  input: {title} event comes from "
            f"/dev/{dev}\n{result.output}\n")
    node.run(" ".join(f"rm -f /tmp/mxh_{dev} /tmp/mxh_{dev}.err;" for _, dev, _ in checks))
    return failures


def _smoke_evdev(node: Node, log) -> int:
    """Send a key, a mouse movement and a click, and read them from the evdev
    devices of the PS/2 keyboard (event0) and mouse (event4) with
    harness/guest/input/evdevread.c.

    The events of one report end with one SYN_REPORT: the X and Y motion of
    one mouse packet come in one report (pckbd marks them with
    INPUT_FLAG_MORE). Y counts down, as in HID and evdev (a PS/2 mouse
    counts up). A device has one reader at a time: when a program such as
    Xorg has it open, skip the check.
    """
    node.push([node.cfg.guest_dir / "input"], "/tmp")
    start = node.run("cd /tmp/input && cc -o evdevread evdevread.c && "
                     "(./evdevread 4 /dev/input/event0 /dev/input/event4 > ev.out 2>&1 &) "
                     "&& sleep 1; cat ev.out")
    if "Device busy" in start.output:
        log("SKIP  evdev: a device is in use (by Xorg?)\n")
        return 0
    for down in (True, False):
        node.send_input([{"type": "key", "data": {
            "down": down, "key": {"type": "qcode", "data": "shift"}}}])
        time.sleep(0.1)
    node.send_input([{"type": "rel", "data": {"axis": "x", "value": 10}},
                     {"type": "rel", "data": {"axis": "y", "value": 5}}])
    time.sleep(0.2)
    for down in (True, False):
        node.send_input([{"type": "btn", "data": {"down": down, "button": "left"}}])
        time.sleep(0.1)
    result = node.run("sleep 4; cat /tmp/input/ev.out", timeout=60)
    got = {"event0": [], "event4": []}
    for m in re.finditer(r"^(event[04]) type (\d+) code (\d+) value (-?\d+)$",
                         result.output, re.M):
        got[m.group(1)].append(tuple(int(v) for v in m.groups()[1:]))
    syn, key, rel = (0, 0), 1, 2
    expected = {
        # KEY_LEFTSHIFT down and up, each in its own report.
        "event0": [(key, 42, 1), (*syn, 0), (key, 42, 0), (*syn, 0)],
        # REL_X and REL_Y in one report; BTN_LEFT down and up.
        "event4": [(rel, 0, 10), (rel, 1, 5), (*syn, 0),
                   (key, 272, 1), (*syn, 0), (key, 272, 0), (*syn, 0)],
    }
    failures = 0
    for dev, title in (("event0", "keyboard"), ("event4", "mouse")):
        passed = got[dev] == expected[dev]
        failures += not passed
        log(f"{'PASS' if passed else 'FAIL'}  evdev: the {title} events come from "
            f"/dev/input/{dev} in reports\n")
    if failures:
        log(result.output + "\n")
    return failures


def _read_ppm(path: Path) -> tuple[int, int, bytes]:
    """Return the width, height and RGB pixels of a binary PPM file."""
    data = path.read_bytes()
    magic, width, height, maxval, pixels = data.split(maxsplit=4)
    if magic != b"P6" or maxval != b"255":
        raise HarnessError(f"{path} is not an 8-bit PPM file")
    return int(width), int(height), pixels


def _smoke_framebuffer(node: Node, log) -> int:
    """Write a pixel to /dev/fb0 and find it on the Bochs display of QEMU."""
    # Start the service again: a new instance sets the default mode, without pan.
    # The DRM driver bochs, which /etc/rc starts on amd64, has the same device.
    node.run("minix-service down bochs 2>/dev/null; minix-service down fb 2>/dev/null; "
             "minix-service up /service/fb -major 19")
    # One red pixel at (0, 0). The pixel format is XRGB8888, little endian.
    result = node.run("printf '\\000\\000\\377\\000' > /dev/fb0")
    with tempfile.TemporaryDirectory() as tmp:
        screen = Path(tmp, "screen.ppm")
        node.screenshot(screen, fmt="ppm", device=FB_DISPLAY_ID)
        width, height, pixels = _read_ppm(screen)
    passed = result.status == 0 and pixels[:3] == b"\xff\x00\x00"
    log(f"{'PASS' if passed else 'FAIL'}  framebuffer: pixel written to /dev/fb0 is on "
        f"the screen ({width}x{height})\n{result.output}\n")
    return not passed


def _install_ports(cfg: Config, node: Node, log) -> bool:
    """Install the ports of 'mxh build ports' (.mxh/ports/ports.tgz) on the node.

    Nothing to do if pkg installed the ports: their packages come from
    'mxh build packages --with-ports'. Return False if no ports are built.
    """
    if node.run("pkg info -e xorg-server").ok:
        log("NOTE  the ports are installed as packages\n")
        return True
    archive = ports.work_dir(cfg) / "ports.tgz"
    if not archive.is_file():
        log("SKIP  no ports: run 'mxh build ports --arch amd64 --smp'\n")
        return False
    node.push([archive], "/tmp")
    node.run_checked("cd / && tar xzf /tmp/ports.tgz && rm /tmp/ports.tgz")
    return True


def _xorg(cfg: Config, node: Node, log) -> int:
    """Check the graphics stack of the ports on the Bochs display of the node.

    The service bochs (the KMS driver of minix/lib/libbochskpi) takes the
    Bochs display from the fb driver. The checks: the DRM device comes,
    drmdevice of libdrm finds its PCI address and IDs
    (DRM_IOCTL_GET_PCIINFO), modetest sets a mode and draws its test
    pattern, which the harness reads from the screen, and the X server 26.1
    starts with the modesetting driver, answers xdpyinfo, and shows the
    color of the root window that xsetroot sets.
    """
    failures = 0
    env = "LD_LIBRARY_PATH=/usr/X11R7/lib PATH=/usr/X11R7/bin:$PATH"
    node.run("minix-service down fb 2>/dev/null; minix-service down bochs 2>/dev/null")
    result = node.run("minix-service up /usr/service/bochs -major 140 && "
                      "n=0; while [ ! -c /dev/dri/card0 ] && [ $n -lt 20 ]; do "
                      "sleep 1; n=$((n+1)); done; ls -l /dev/dri/card0")
    passed = result.ok
    failures += not passed
    log(f"{'PASS' if passed else 'FAIL'}  the bochs service makes /dev/dri/card0 for the "
        f"Bochs display\n{result.output}\n")
    if not passed or not _install_ports(cfg, node, log):
        node.run("minix-service down bochs 2>/dev/null")
        return failures
    try:
        result = node.run(f"{env} drmdevice")
        passed = (result.ok and "vendor_id     1234" in result.output
                  and "device_id     1111" in result.output
                  and "nodes[0] /dev/dri/card0" in result.output)
        failures += not passed
        log(f"{'PASS' if passed else 'FAIL'}  libdrm: drmGetDevices2() finds the Bochs "
            f"display 1234:1111 and its node\n{result.output}\n")

        # modetest waits for a key while the mode is set: its input is a
        # pipe that stays open for 20 seconds.
        result = node.run(f"conn=$({env} modetest -M bochs-drm -c | "
                          "awk '$3 == \"connected\" {print $1; exit}'); "
                          f"(sleep 20 | {env} modetest -M bochs-drm "
                          "-s $conn:1024x768 > /tmp/modetest.log 2>&1 &); "
                          "sleep 4; cat /tmp/modetest.log")
        with tempfile.TemporaryDirectory() as tmp:
            screen = Path(tmp, "screen.ppm")
            node.screenshot(screen, fmt="ppm", device=FB_DISPLAY_ID)
            width, height, pixels = _read_ppm(screen)
        # The SMPTE bars of modetest: light gray at the left, blue at the
        # right of the top line.
        right = (width - 1) * 3
        passed = ((width, height) == (1024, 768) and pixels[:3] == b"\xc0\xc0\xc0"
                  and pixels[right:right + 3] == b"\x00\x00\xc0")
        failures += not passed
        log(f"{'PASS' if passed else 'FAIL'}  modetest sets 1024x768 on the Bochs display "
            f"and its test pattern is on the screen ({width}x{height}, first pixel "
            f"{pixels[:3].hex()}, last pixel of the line {pixels[right:right + 3].hex()})\n"
            f"{result.output}\n")
        node.run("ps ax | awk '/[m]odetest -M/ {print $1}' | xargs kill 2>/dev/null; "
                 "sleep 1")

        failures += _xorg_dirtyfb(cfg, node, log)
        failures += _xorg_server(cfg, node, log, env)
        # The DRM device has one master: the X server on :1 must be gone.
        node.run("ps ax | awk '/[X]org :1/ {print $1}' | xargs kill 2>/dev/null; "
                 "n=0; while ps ax | grep -q '[X]org :1' && [ $n -lt 20 ]; do "
                 "sleep 1; n=$((n+1)); done")
        failures += _xorg_noconfig(node, log, env)
    finally:
        node.run("ps ax | awk '/[m]odetest -M|[X]org :[12]/ {print $1}' | "
                 "xargs kill 2>/dev/null; sleep 1; minix-service down bochs")
    return failures


def _xorg_dirtyfb(cfg: Config, node: Node, log) -> int:
    """Check DRM_IOCTL_MODE_DIRTYFB of the bochs driver as the modesetting
    driver of the X server uses it (harness/guest/xorg/dirtyfb.c): the
    driver copies the damage of a dumb buffer to the screen."""
    node.push([cfg.repo / "harness" / "guest" / "xorg" / "dirtyfb.c"], "/tmp")
    result = node.run("cd /tmp && cc -I/usr/X11R7/include -I/usr/X11R7/include/libdrm "
                      "-o dirtyfb dirtyfb.c -L/usr/X11R7/lib -Wl,-rpath,/usr/X11R7/lib "
                      "-ldrm && (./dirtyfb 10 > /tmp/dirtyfb.out 2>&1 &) && "
                      "n=0; while ! grep -q ready /tmp/dirtyfb.out && [ $n -lt 20 ]; do "
                      "sleep 1; n=$((n+1)); done; cat /tmp/dirtyfb.out")
    with tempfile.TemporaryDirectory() as tmp:
        screen = Path(tmp, "screen.ppm")
        node.screenshot(screen, fmt="ppm", device=FB_DISPLAY_ID)
        width, height, pixels = _read_ppm(screen)
    inside = (150 * width + 150) * 3
    passed = ("ready" in result.output and (width, height) == (1024, 768)
              and pixels[:3] == b"\xff\x00\x00"
              and pixels[inside:inside + 3] == b"\x00\xff\x00")
    log(f"{'PASS' if passed else 'FAIL'}  bochs: DRM_IOCTL_MODE_DIRTYFB copies the damage "
        f"of a dumb buffer to the screen ({width}x{height}, pixel (0,0) "
        f"{pixels[:3].hex()}, pixel (150,150) {pixels[inside:inside + 3].hex()})\n"
        f"{result.output}\n")
    node.run("ps ax | awk '/[.]\\/dirtyfb/ {print $1}' | xargs kill 2>/dev/null; sleep 1")
    return not passed


def _xorg_server(cfg: Config, node: Node, log, env: str) -> int:
    """Start the X server of the ports on display :1 with the modesetting
    driver on /dev/dri/card0, and check it with xdpyinfo and with the color
    of the root window on the screen."""
    failures = 0
    node.push([cfg.repo / "harness" / "guest" / "xorg" / "modesetting.conf"], "/tmp")
    result = node.run(
        # -noreset: the server keeps the root window of xsetroot after the
        # last client goes.
        f"({env} Xorg :1 -config /tmp/modesetting.conf -nolisten tcp -noreset "
        "-logfile /tmp/Xorg.1.log > /tmp/Xorg.1.out 2>&1 &); "
        "n=0; while ! DISPLAY=:1 /usr/X11R7/bin/xdpyinfo > /tmp/xdpyinfo.out 2>&1 "
        "&& [ $n -lt 30 ]; do sleep 1; n=$((n+1)); done; "
        "head -5 /tmp/xdpyinfo.out; grep EE /tmp/Xorg.1.log")
    passed = "X.Org version: 1.26" in result.output
    failures += not passed
    log(f"{'PASS' if passed else 'FAIL'}  the X server 26.1 starts with the modesetting "
        f"driver on /dev/dri/card0 and answers xdpyinfo\n{result.output}\n")
    if not passed:
        log(node.run("tail -40 /tmp/Xorg.1.log; cat /tmp/Xorg.1.out").output + "\n")
        return failures

    # The X server runs xkbcomp of the ports with the data of
    # xkeyboard-config. The xkbcomp of the base system does not know the
    # key symbols of the X server 26.1 (for example XF86TouchpadOn).
    # Warnings about keys with two definitions come from the data and are
    # not errors.
    result = node.run("grep -e 'Error:' -e 'Internal error:' -e keysym /tmp/Xorg.1.out; "
                      "DISPLAY=:1 /usr/X11R7/bin/setxkbmap -print")
    passed = "rror:" not in result.output and "keysym" not in result.output \
        and "evdev" in result.output
    failures += not passed
    log(f"{'PASS' if passed else 'FAIL'}  xkbcomp compiles the evdev keymap with no "
        f"errors\n{result.output}\n")

    result = node.run("DISPLAY=:1 /usr/X11R7/bin/xsetroot -solid '#3060a0' && sleep 2 && "
                      "DISPLAY=:1 /usr/X11R7/bin/xrandr | head -3")
    with tempfile.TemporaryDirectory() as tmp:
        screen = Path(tmp, "screen.ppm")
        node.screenshot(screen, fmt="ppm", device=FB_DISPLAY_ID)
        width, height, pixels = _read_ppm(screen)
    last = (width * height - 1) * 3
    passed = ((width, height) == (1024, 768) and pixels[:3] == b"\x30\x60\xa0"
              and pixels[last:last + 3] == b"\x30\x60\xa0")
    failures += not passed
    log(f"{'PASS' if passed else 'FAIL'}  the root window of the X server has the color "
        f"of xsetroot on the screen ({width}x{height}, first pixel {pixels[:3].hex()}, "
        f"last pixel {pixels[last:last + 3].hex()})\n{result.output}\n")
    failures += _xorg_input(cfg, node, log)
    failures += _xorg_mesa(cfg, node, log, env)
    return failures


def _xorg_noconfig(node: Node, log, env: str) -> int:
    """Start the X server with no configuration file. The modesetting driver
    must find the DRM device, and libudev must give the keyboard and the
    mouse of pckbd (/dev/input/event0 and event4) to the evdev driver. The
    evdev devices of the slots without a driver must not be input devices
    of the X server."""
    result = node.run(
        "test ! -e /etc/X11/xorg.conf && test ! -e /usr/X11R7/etc/X11/xorg.conf && "
        f"({env} Xorg :2 -nolisten tcp -logfile /tmp/Xorg.2.log > /tmp/Xorg.2.out 2>&1 &); "
        "n=0; while ! DISPLAY=:2 /usr/X11R7/bin/xinput list > /tmp/xinput2.out 2>&1 "
        "&& [ $n -lt 30 ]; do sleep 1; n=$((n+1)); done; sleep 2; "
        "DISPLAY=:2 /usr/X11R7/bin/xinput list; "
        "grep -e 'modeset(0): using' -e 'config/udev: Adding' /tmp/Xorg.2.log")
    out = result.output
    added = re.findall(r"config/udev: Adding input device .*\((/dev/input/event\d+)\)", out)
    passed = ("MINIX-CS pckbd keyboard" in out and "MINIX-CS pckbd mouse" in out
              and sorted(set(added)) == ["/dev/input/event0", "/dev/input/event4"])
    log(f"{'PASS' if passed else 'FAIL'}  the X server starts with no xorg.conf: "
        f"modesetting finds the DRM device, and libudev gives only the pckbd keyboard "
        f"and mouse (event0, event4) to the evdev driver\n{out}\n")
    if not passed:
        log(node.run("tail -40 /tmp/Xorg.2.log; cat /tmp/Xorg.2.out").output + "\n")
    node.run("ps ax | awk '/[X]org :2/ {print $1}' | xargs kill 2>/dev/null; sleep 2")
    return not passed


def _xorg_mesa(cfg: Config, node: Node, log, env: str) -> int:
    """Check OpenGL of Mesa (the softpipe driver) through GLX of the X server
    on display :1, and EGL on the DRM device without X (GBM)."""
    checks = []
    # The X server finds swrast_dri.so of Mesa in dridriverdir of dri.pc.
    # The value must be the path on the node, not the one in the sysroot of
    # the ports build.
    result = node.run("grep -E 'GLX|AIGLX' /tmp/Xorg.1.log")
    checks.append(("GLX: the X server loads the swrast DRI driver of Mesa "
                   "from /usr/X11R7/lib/dri",
                   "AIGLX error" not in result.output and
                   "no usable GL providers" not in result.output, result))
    result = node.run(f"DISPLAY=:1 {env} glxinfo -B 2>&1 | head -30")
    checks.append(("GLX: glxinfo shows the softpipe renderer of Mesa 26",
                   "softpipe" in result.output and "Mesa 26." in result.output, result))
    result = node.run(f"DISPLAY=:1 {env} sh -c 'glxgears -info > /tmp/gears.out 2>&1 & "
                      "p=$!; sleep 12; kill $p; cat /tmp/gears.out'", timeout=60)
    frames = [int(m) for m in re.findall(r"(\d+) frames in", result.output)]
    checks.append(("GLX: glxgears draws frames", bool(frames) and max(frames) > 0, result))
    node.push([cfg.repo / "harness" / "guest" / "xorg" / "eglgbm.c"], "/tmp")
    result = node.run("cd /tmp && cc -I/usr/X11R7/include -o eglgbm eglgbm.c "
                      "-L/usr/X11R7/lib -Wl,-rpath,/usr/X11R7/lib "
                      "-Wl,-rpath-link,/usr/X11R7/lib -lEGL -lGLESv2 -lgbm && "
                      "./eglgbm 2>&1", timeout=120)
    checks.append(("EGL: OpenGL ES 2 on a GBM device of /dev/dri/card0, without X, "
                   "clears a renderbuffer to green",
                   "eglgbm: all checks pass" in result.output, result))
    node.push([cfg.repo / "harness" / "guest" / "xorg" / "drmnames.c"], "/tmp")
    result = node.run("cd /tmp && cc -I/usr/X11R7/include -I/usr/X11R7/include/libdrm "
                      "-o drmnames drmnames.c -L/usr/X11R7/lib "
                      "-Wl,-rpath,/usr/X11R7/lib -ldrm && ./drmnames 2>&1")
    checks.append(("libdrm: the render node of /dev/dri/card0 is /dev/dri/renderD128 "
                   "(the name that DRI3Open of the X server opens)",
                   "drmnames: all checks pass" in result.output, result))
    node.push([cfg.repo / "harness" / "guest" / "xorg" / "dmabufsize.c"], "/tmp")
    result = node.run("cd /tmp && cc -I/usr/X11R7/include -I/usr/X11R7/include/libdrm "
                      "-o dmabufsize dmabufsize.c -L/usr/X11R7/lib "
                      "-Wl,-rpath,/usr/X11R7/lib -ldrm && ./dmabufsize 2>&1")
    checks.append(("dma-buf: lseek(SEEK_END) gives the size of the buffer (iris "
                   "reserves that much GPU address space for an imported buffer)",
                   "dmabufsize: all checks pass" in result.output, result))
    failures = 0
    for title, passed, res in checks:
        failures += not passed
        log(f"{'PASS' if passed else 'FAIL'}  {title}\n{res.output}\n")
    return failures


def _xorg_input(cfg: Config, node: Node, log) -> int:
    """Send a key, a click and a mouse movement through QMP, and read them as
    X events (harness/guest/xorg/xinputread.c). The X server reads the evdev
    devices of the PS/2 keyboard and mouse with xf86-input-evdev
    (harness/guest/xorg/modesetting.conf)."""
    node.push([cfg.repo / "harness" / "guest" / "xorg" / "xinputread.c"], "/tmp")
    start = node.run("cd /tmp && cc -I/usr/X11R7/include -o xinputread xinputread.c "
                     "-L/usr/X11R7/lib -Wl,-rpath,/usr/X11R7/lib -Wl,-rpath-link,/usr/X11R7/lib "
                     "-lX11 && "
                     "(DISPLAY=:1 ./xinputread 6 > /tmp/xinput.out 2>&1 &) && "
                     "n=0; while ! grep -q ready /tmp/xinput.out && [ $n -lt 10 ]; do "
                     "sleep 1; n=$((n+1)); done; cat /tmp/xinput.out")
    for down in (True, False):
        node.send_input([{"type": "key", "data": {
            "down": down, "key": {"type": "qcode", "data": "a"}}}])
        time.sleep(0.1)
    for down in (True, False):
        node.send_input([{"type": "btn", "data": {"down": down, "button": "left"}}])
        time.sleep(0.1)
    node.send_input([{"type": "rel", "data": {"axis": "x", "value": 40}},
                     {"type": "rel", "data": {"axis": "y", "value": 30}}])
    result = node.run("sleep 6; cat /tmp/xinput.out; grep -i evdev /tmp/Xorg.1.log | "
                      "grep -i 'EE\\|initialized\\|keyboard\\|pointer' | head -8",
                      timeout=60)
    lines = result.output.splitlines()
    motion = [tuple(map(int, line.split()[1:3])) for line in lines
              if re.fullmatch(r"motion -?\d+ -?\d+", line)]
    # X key code = evdev key code + 8: KEY_A (30) is 38.
    checks = [
        ("a key press and release come as X key events (KEY_A, key code 38)",
         "key 38 down" in lines and "key 38 up" in lines),
        ("a click of the left button comes as X button 1",
         "button 1 down" in lines and "button 1 up" in lines),
        # The pointer starts in the center of the 1024x768 screen.
        ("a mouse movement right and down moves the X pointer right and down",
         bool(motion) and motion[-1][0] > 512 and motion[-1][1] > 384),
    ]
    failures = 0
    for title, passed in checks:
        failures += not passed
        log(f"{'PASS' if passed else 'FAIL'}  X input: {title}\n")
    if failures:
        log(start.output + "\n" + result.output + "\n")
    return failures


def _smoke_virtiofs(node: Node, share: Path, log) -> int:
    """Check the virtiofs mount of the node in both directions."""
    work = share / ".mxh_smoke"
    guest = f"{SHARE_MOUNTPOINT}/.mxh_smoke"
    payload = bytes(range(256)) * 1024 + b"end"  # Larger than one request.
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir()
    (work / "from_host.bin").write_bytes(payload)

    # Each check returns the guest result and True if the check passed.
    def guest_reads():
        result = node.run(f"cksum < {guest}/from_host.bin")
        host = subprocess.run(["cksum"], input=payload, capture_output=True).stdout
        return result, result.ok and result.output.split()[:2] == host.decode().split()[:2]

    def guest_writes():
        result = node.run(f"cp {guest}/from_host.bin {guest}/from_guest.bin")
        return result, result.ok and (work / "from_guest.bin").read_bytes() == payload

    def guest_changes_names():
        result = node.run(f"mkdir {guest}/d && mv {guest}/from_guest.bin {guest}/d/moved.bin"
                          f" && rm {guest}/from_host.bin && ls {guest}/d")
        return result, (result.ok and (work / "d" / "moved.bin").exists()
                        and not (work / "from_host.bin").exists())

    def guest_sees_new_host_file():
        (work / "late.txt").write_text("late\n")
        result = node.run(f"sleep 2; cat {guest}/late.txt")
        return result, result.ok and result.output.strip() == "late"

    checks = [("virtiofs: guest reads a host file", guest_reads),
              ("virtiofs: guest writes a file", guest_writes),
              ("virtiofs: mkdir, rename and unlink", guest_changes_names),
              ("virtiofs: guest sees a new host file", guest_sees_new_host_file)]
    failures = 0
    try:
        for title, check in checks:
            result, passed = check()
            failures += not passed
            log(f"{'PASS' if passed else 'FAIL'}  {title}\n{result.output}\n")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return failures


# A guest check is (title, build command, run command). The commands run in
# the guest directory that holds the sources of a directory of harness/guest.

# The checks of harness/guest/threads.
THREAD_CHECKS = [
    ("the threads of the receive pool of a service take the requests to the "
     "leader (SENDREC and SENDA) and reply as the leader",
     "cc -static -D_MINIX_SYSTEM=1 -o pool_drv pool_drv.c -lsys -lpthread",
     "sh pool.sh"),
    ("the threads of a service are on different CPUs also when one CPU has fewer "
     "processes than the others",
     "cc -static -D_MINIX_SYSTEM=1 -o pool_drv pool_drv.c -lsys -lpthread",
     "sh pool.sh uneven"),
    ("TLS, dynamic program",
     "cc -o tls -DWITH_MODULE tls.c && cc -shared -fPIC -o tlsmod.so tlsmod.c",
     "./tls"),
    ("TLS, static program", "cc -static -o tls-static tls.c", "./tls-static"),
    ("kernel threads, dynamic program", "cc -o lwp lwp.c", "./lwp"),
    ("kernel threads, static program", "cc -static -o lwp-static lwp.c", "./lwp-static"),
    ("a thread that has a read lock takes it again while a writer waits",
     "cc -o rwlock_recurse rwlock_recurse.c -lpthread", "./rwlock_recurse"),
    ("stack of the main thread, dynamic program", "cc -o stack stack.c", "./stack"),
    ("stack of the main thread, static program",
     "cc -static -o stack-static stack.c", "./stack-static"),
    ("rtld locks its state",
     "cc -shared -fPIC -o tlsmod.so tlsmod.c && "
     "cc -o rtld_lock rtld_lock.c -lpthread", "./rtld_lock"),
    ("static TLS of a shared object with only .tbss",
     "cc -shared -fPIC -o tbssmod.so tbssmod.c && "
     "cc -shared -fPIC -o tbssie.so tbssie.c ./tbssmod.so && "
     "cc -o tbss tbss.c ./tbssmod.so ./tbssie.so -lpthread",
     "LD_LIBRARY_PATH=. ./tbss"),
    ("park and unpark, dynamic program", "cc -o park park.c", "./park"),
    ("park and unpark, static program", "cc -static -o park-static park.c", "./park-static"),
    ("POSIX semaphores", "cc -o semaphore semaphore.c -lpthread",
     "./semaphore"),
    ("cancellation points mq_receive and mq_timedsend",
     "cc -o mq_cancel mq_cancel.c -lpthread", "./mq_cancel"),
    ("cancellation point aio_suspend",
     "cc -o aio_cancel aio_cancel.c -lpthread", "./aio_cancel"),
    ("a worker thread of aio waits for the lock of aio (it used the pthread "
     "structure that it does not have)",
     "cc -o aio_lock aio_lock.c -lpthread", "./aio_lock"),
    ("cancellation point kevent",
     "cc -o kevent_cancel kevent_cancel.c -lpthread", "./kevent_cancel"),
    ("pread and pwrite do not use the file offset of other threads",
     "cc -o pread pread.c -lpthread", "./pread"),
    ("wait4 in a thread that is not the main thread",
     "cc -o waitpid waitpid.c -lpthread", "./waitpid"),
    ("the kernel writes the CPU of each thread (lwpctl)",
     "cc -o curcpu curcpu.c -lpthread", "./curcpu"),
    ("the working directory and umask apply to all threads of a process",
     "cc -o procdirs procdirs.c -lpthread", "./procdirs"),
    ("the IDs and the session apply to all threads of a process",
     "cc -o thrids thrids.c -lpthread", "./thrids"),
    ("a signal for the process goes to a thread that does not block it",
     "cc -o sigthread sigthread.c -lpthread", "./sigthread"),
    ("exec in a process with threads ends the threads",
     "cc -o threxec threxec.c -lpthread", "./threxec"),
    ("fork() stops the writes of the other threads (needs 3 CPUs)",
     "cc -o forktlb forktlb.c -lpthread", "./forktlb"),
    ("ptrace(2) stops a process on all CPUs (needs 3 CPUs)",
     "cc -o tracestop tracestop.c", "./tracestop"),
    ("_lwp_create(2) sets the thread ID before the thread runs",
     "cc -o lwplid lwplid.c", "./lwplid"),
    ("a stop in the FPU trap stops the process on all CPUs (needs 2 CPUs)",
     "cc -o fpustop fpustop.c", "./fpustop"),
    ("guard pages of thread stacks", "cc -o guard guard.c -lpthread",
     "./guard"),
    ("sigwait and sigtimedwait",
     "cc -o sigwait sigwait.c -lpthread", "./sigwait"),
    ("libpthread, dynamic program", "cc -o pthread pthread.c -lpthread", "./pthread"),
    ("libpthread, static program",
     "cc -static -o pthread-static pthread.c -lpthread", "./pthread-static"),
    ("thread_local destructors, dynamic program",
     "c++ -std=c++11 -pthread -o thread_local_dtor thread_local_dtor.cpp",
     "./thread_local_dtor"),
    ("thread_local destructors, static program",
     "c++ -std=c++11 -static -pthread -o thread_local_dtor-static thread_local_dtor.cpp",
     "./thread_local_dtor-static"),
    ("libc++ threads, dynamic program",
     "c++ -std=c++14 -pthread -o std_thread std_thread.cpp", "./std_thread"),
    ("libc++ threads, static program",
     "c++ -std=c++14 -static -pthread -o std_thread-static std_thread.cpp",
     "./std_thread-static"),
]

# Checks of GNU bash (external/gpl3/bash) in harness/guest/bash.
BASH_CHECKS = [
    ("bash language features and system support", "true", "bash features.sh"),
    ("interactive bash: Ctrl+C, Ctrl+Z, bg, fg and SIGTTIN on a pseudo-terminal",
     "cc -o jobctl jobctl.c -lutil", "./jobctl"),
]

# The flags for FreeBSD kernel code that uses the FreeBSD driver shim
# (minix/lib/libfbsdkpi). Programs link with -lfbsdkpi -lpthread.
FBSDKPI_CC = ("cc -nostdinc -ffreestanding -D__FreeBSD__=15 -D_KERNEL -DKLD_MODULE "
              "-DINVARIANTS -DINVARIANT_SUPPORT "
              "-include /usr/include/fbsdkpi/fbsdkpi_rename.h -I/usr/include/fbsdkpi")

# The flags for Linux kernel code that uses LinuxKPI (minix/lib/liblinuxkpi)
# on the FreeBSD driver shim, as in minix/lib/liblinuxkpi/Makefile: the
# LinuxKPI headers come before the FreeBSD headers. Programs link
# statically with -llinuxkpi -lfbsdkpi -lsys -lpthread.
LKPI_INC = "/usr/include/fbsdkpi/compat/linuxkpi"
LINUXKPI_CC = ("cc -nostdinc -ffreestanding -D__FreeBSD__=15 -D_KERNEL -DKLD_MODULE "
               "-DINVARIANTS -DINVARIANT_SUPPORT "
               "-include /usr/include/fbsdkpi/fbsdkpi_rename.h "
               f"-I{LKPI_INC}/common/include -I{LKPI_INC}/dummy/include "
               f"-include {LKPI_INC}/common/include/linux/kconfig.h "
               "-I/usr/include/fbsdkpi")

# The flags for a DRM driver on the DRM core of drm-kmod
# (minix/lib/libdrmkpi), as in minix/lib/libdrmkpi/Makefile: the LinuxKPI
# flags with the configuration and the headers of drm-kmod. Programs link
# statically with -ldrmkpi -llinuxkpi -lfbsdkpi -lchardriver -lsys
# -lpthread.
DRM_INC = "/usr/include/fbsdkpi/drm-kmod"
DRMKPI_CC = ("cc -nostdinc -ffreestanding -D__FreeBSD__=15 -D_KERNEL -DKLD_MODULE "
             "-DINVARIANTS -DINVARIANT_SUPPORT "
             "-include /usr/include/fbsdkpi/fbsdkpi_rename.h "
             f"-I{DRM_INC}/linuxkpi/gplv2/include -I{DRM_INC}/linuxkpi/bsd/include "
             f"-I{LKPI_INC}/common/include -I{LKPI_INC}/dummy/include "
             f"-include {LKPI_INC}/common/include/linux/kconfig.h "
             f"-include {LKPI_INC}/common/include/linux/compiler_types.h "
             f"-include {DRM_INC}/drmkpi_config.h "
             f"-I{DRM_INC}/include -I{DRM_INC}/include/drm "
             f"-I{DRM_INC}/include/uapi -I/usr/include/fbsdkpi "
             "'-DKBUILD_MODNAME=\"drmtest\"'")

# Checks of the FreeBSD driver shim in harness/guest/fbsdkpi.
FBSDKPI_CHECKS = [
    ("kobj, newbus, kthread, mutex, sleep, taskqueue and callout of the FreeBSD driver shim",
     f"{FBSDKPI_CC} -o newbus newbus.c -lfbsdkpi -lpthread", "./newbus"),
    ("sx, rwlock, condvar, sleep queues and wakeup_one of the FreeBSD driver "
     "shim; MTX_RECURSE and SX_RECURSE give recursive locks; the owner of "
     "a mutex can destroy it",
     f"{FBSDKPI_CC} -o locks locks.c -lfbsdkpi -lpthread", "./locks"),
    ("kernel memory of the FreeBSD driver shim: malloc(9) blocks in one "
     "page, contigmalloc(9), UMA zones, counter(9)",
     f"{FBSDKPI_CC} -o kmem kmem.c -lfbsdkpi -lpthread", "./kmem"),
    ("virtual CPU of the FreeBSD driver shim: critical sections exclude "
     "each other, sequentially consistent fences, PCPU and DPCPU, "
     "mi_switch, ck_epoch, pctrie, group taskqueues",
     f"{FBSDKPI_CC} -o kserv kserv.c -lfbsdkpi -lpthread", "./kserv"),
    ("a taskqueue of the FreeBSD driver shim with more threads than process "
     "slots: at most max(ncpu, 4) threads run, fork() works, the tasks run, "
     "and taskqueue_free() ends",
     f"{FBSDKPI_CC} -o tqthreads tqthreads.c -lfbsdkpi -lpthread",
     "./tqthreads"),
    ("LinuxKPI on the FreeBSD driver shim: kmalloc, jiffies, kthreads and "
     "their tasks, spin locks and mutexes, completions, work and delayed "
     "work, RCU, tasklets, hrtimers, IDR, xarray; smp_mb() in a process",
     f"{LINUXKPI_CC} -static -o lkpi lkpi.c -llinuxkpi -lfbsdkpi -lsys "
     "-lpthread", "./lkpi"),
    ("PCI bus of the FreeBSD driver shim: a FreeBSD driver for the edu device "
     "of QEMU in a service (BAR, interrupt thread, bus_dma, detach); a "
     "thread that starts before pci_reserve uses the BAR and the IRQ line; "
     "malloc(9) memory has physical pages before the first access; "
     "contigmalloc(9) and bus_dmamem_alloc(9) of 1 MB below the DMA limit "
     "of 256 MB; "
     "pci_find_bsf, pci_find_class_from and pci_find_bar",
     f"{FBSDKPI_CC} -c edu.c && cc -static -D_MINIX_SYSTEM=1 -o edu_drv "
     "edu_main.c edu.o -lfbsdkpi -lsys -lpthread", "sh edu.sh"),
    ("a Linux PCI driver for the edu device on LinuxKPI in a service: "
     "pci_register_driver, the resource list of the PCI bus "
     "(pci_request_regions, pci_iomap), request_irq with work, "
     "dma_alloc_coherent with DMA, request_firmware from /lib/firmware, "
     "remove; MSI (pci_enable_msi, pci_disable_msi), and the INTx line of "
     "the next driver after a driver that ends with MSI",
     f"{LINUXKPI_CC} -c lkpi_edu.c && cc -static -D_MINIX_SYSTEM=1 -o "
     "lkpi_edu_drv lkpi_edu_main.c lkpi_edu.o -llinuxkpi -lfbsdkpi -lsys "
     "-lpthread", "mkdir -p /lib/firmware/lkpi_edu && "
     "printf 'lkpi_edu firmware 1\\n' > /lib/firmware/lkpi_edu/test-fw.bin && "
     "sh edu.sh lkpi_edu_drv msi && sh edu.sh lkpi_edu_drv"),
    ("a Linux DRM PCI driver (the name \"drmn\") on LinuxKPI in a service: "
     "the vgapci bus of the shim (dev/pci/vga_pci.c) attaches to the display "
     "device 1234:1111, and the DRM driver attaches to vgapci; the "
     "configuration space, pci_request_regions and pci_iomap through vgapci; "
     "__get_free_pages and free_pages (the direct map), a large "
     "scatter/gather table",
     f"{LINUXKPI_CC} -c lkpi_vga.c && cc -static -D_MINIX_SYSTEM=1 -o "
     "lkpi_vga_drv lkpi_vga_main.c lkpi_vga.o -llinuxkpi -lfbsdkpi -lsys "
     "-lpthread", "sh edu.sh lkpi_vga_drv"),
    ("the console output of the shim in a system service (no open file "
     "descriptors) goes to the kernel log",
     "cc -static -D_MINIX_SYSTEM=1 -o shimlog_drv shimlog_main.c -lfbsdkpi "
     "-lsys -lpthread", "sh shimlog.sh"),
    ("a DRM driver on the DRM core of drm-kmod in a service: the version, "
     "KMS resources and modes of a virtual connector, a dumb buffer (GEM "
     "shmem pages) with mmap through a fault handler, PRIME (a dma-buf "
     "descriptor, an import in a child process), select of a dma-buf and "
     "of its sync_file, a frame buffer and a "
     "mode set with the atomic helpers; DRM_IOCTL_GET_PCIINFO (libdrmkpi) "
     "gives the PCI address and IDs",
     f"{DRMKPI_CC} -c drmtest_drv.c && cc -static -D_MINIX_SYSTEM=1 -o "
     "drmtest_drv drmtest_main.c drmtest_drv.o -ldrmkpi -llinuxkpi -lfbsdkpi "
     "-lchardriver -lsys -lpthread && cc -o drmtest drmtest.c",
     "sh drmtest.sh"),
    ("the configuration of the i915 service gives the privileges of i915 "
     "on a real GPU: the host bridge, IOPENABLE and IRQCTL",
     "true", "sh i915conf.sh"),
    ("i915 on a real Intel GPU maps the IGD OpRegion and finds the VBT "
     "(no check on a node with no Intel GPU)",
     "true", "sh i915hw.sh"),
    ("rc starts i915 at boot on a computer with an Intel display controller "
     "unless rc.conf sets i915=NO, and not on a node with no Intel display "
     "controller (rc started i915 only with i915=YES)",
     "true", "sh i915boot.sh"),
    ("Xorg with the intel driver (SNA) on i915 starts and answers a client: "
     "the GEM mmap ioctl (vm_map_find) with a cleared argument (no check on "
     "a node with no Intel GPU or no X11 sets)",
     "true", "sh xintel.sh"),
    ("a GTT map of an i915 GEM object: the pages of the GTT aperture are "
     "fictitious pages of the shim; the data of the map and of PREAD are "
     "the same (no check on a node with no i915 device)",
     "cc -o i915gtt i915gtt.c", "./i915gtt"),
    ("the i915 driver of drm-kmod (libi915kpi): a service with all of i915 "
     "links and starts with no Intel GPU; the stolen memory quirk "
     "(pci_cfgregread) and the TSC frequency; the installed i915 service: "
     "an open of /dev/drm/0 with no GPU fails, and dri/card0 does not exist",
     "cc -static -D_MINIX_SYSTEM=1 -o i915_drv i915_main.c "
     "-Wl,--whole-archive -li915kpi -Wl,--no-whole-archive -ldrmkpi "
     "-llinuxkpi -lfbsdkpi -lchardriver -lsys -lpthread && cc -o i915open "
     "i915open.c",
     "sh i915.sh"),
    ("a driver sets the pages of a memory object for mmap from a thread: a "
     "RAM page of another object (VM_MEMOBJ_LINK) and device memory of the "
     "edu device (VM_MEMOBJ_SETPHYS); VM refuses memory that the driver may "
     "not use",
     "cc -static -D_MINIX_SYSTEM=1 -o memobj_phys_drv memobj_phys_drv.c "
     "-lchardriver -lsys -lpthread && cc -o memobj_phys memobj_phys.c",
     "sh memobj_phys.sh"),
    ("mmap of a device of the shim: the pages of a VM object of a FreeBSD "
     "driver (the direct map of the shim), device memory through a device "
     "pager and d_mmap(); the pages that a process maps stay with it when "
     "the driver frees them; contiguous pages",
     f"{FBSDKPI_CC} -c vmmap_drv.c && cc -static -D_MINIX_SYSTEM=1 -o "
     "vmmap_drv vmmap_main.c vmmap_drv.o -lfbsdkpi -lchardriver -lsys "
     "-lpthread && cc -o vmmap_test vmmap_test.c", "sh vmmap.sh"),
    ("mmap of a device of a Linux driver on LinuxKPI: RAM pages through a "
     "fault handler with vmf_insert_pfn, a BAR through a fault handler "
     "(fictitious pages of a registered range), a BAR with "
     "io_remap_pfn_range (the scatter/gather pager); a misc device with "
     "THIS_MODULE; an ioctl with copy_from_user and copy_to_user (the system "
     "call vector of the process); shmem pages of 20 pages (the empty "
     "children of new radix tree nodes) and the pager methods of each "
     "object type; unmap_mapping_range and a new page at the next access "
     "(the revoke and the pager of VM); write-combining and uncached "
     "mappings (vm_page_prot, the PAT of the kernel, the cache mode of the "
     "memory object); ioremap and ioremap_wc (pmap_mapdev_attr)",
     f"{LINUXKPI_CC} -c lkmmap_drv.c && cc -static -D_MINIX_SYSTEM=1 -o "
     "lkmmap_drv lkmmap_main.c lkmmap_drv.o -llinuxkpi -lfbsdkpi "
     "-lchardriver -lsys -lpthread && cc -o lkmmap_test lkmmap_test.c",
     "sh lkmmap.sh"),
    ("character devices of the shim: a FreeBSD cdevsw driver in a service "
     "with fbsdkpi_cdev_task(): private data of each open, read and write "
     "with uiomove, ioctl with copyout, O_NONBLOCK, select, a signal that "
     "interrupts a read that waits, d_close at the last close; more than 256 "
     "devices, the list of the devices of the cdevsw, and an alias",
     f"{FBSDKPI_CC} -c cdev_drv.c && cc -static -D_MINIX_SYSTEM=1 -o "
     "cdev_drv cdev_main.c cdev_drv.o -lfbsdkpi -lchardriver -lsys "
     "-lpthread && cc -o cdev_test cdev_test.c", "sh cdev.sh"),
]

# The devices of the node of the fbsdkpi suite. edu: a PCI device with
# registers. ivshmem-plain: a PCI device whose BAR 2 is RAM of the host
# (lkmmap: the cache modes of ioremap()).
FBSDKPI_QEMU_ARGS = ["-device", "edu",
                     "-object", "memory-backend-ram,id=lkmshm,size=1M",
                     "-device", "ivshmem-plain,memdev=lkmshm"]


def _fbsdkpi(cfg: Config, node: Node, log) -> int:
    """Run FBSDKPI_CHECKS on the node, started again with FBSDKPI_QEMU_ARGS."""
    node.machine.stop()
    try:
        node.start(extra=FBSDKPI_QEMU_ARGS)
        return _guest_checks(cfg, node, log, "fbsdkpi", FBSDKPI_CHECKS)
    finally:
        node.machine.stop()
        node.start()

# The values of the battery suite for the SSDT of aml.battery_ssdt_body().
# BAT0: 3800 mAh full, 1900 mAh left, 1000 mA, at the design voltage
# 11.4 V: 43320 mWh, 21660 mWh, 11400 mW. BAT1: 23000 mWh of 23000 mWh.
# Together: 44660 of 66320 mWh (67%), 44660 * 60 / 11400 = 235 minutes.
BATTERY_EXPECT = [
    ("hw.acpi.battery.units", "2"),
    ("hw.acpi.battery.life", "67"),
    ("hw.acpi.battery.time", "235"),
    ("hw.acpi.battery.state", "1"),
    ("hw.acpi.battery.rate", "11400"),
    ("hw.acpi.acline", "0"),
]
BATTERY_APM = [("-a", "0"), ("-b", "0"), ("-l", "67"), ("-t", str(235 * 60))]
# The programs of harness/guest/battery.
BATTERY_CHECKS = [
    ("the ioctls of /dev/acpi give the values of each battery and of the "
     "AC adapter", "cc -o acpiio acpiio.c", "./acpiio"),
]
# acpiconf(8) of FreeBSD and the files that it and upower.c need (paths in
# base.txz). The suite puts only these in /compat/freebsd: the full run
# time of the fbsd suite does not fit on /usr of a node with X11.
BATTERY_FREEBSD = ["libexec/ld-elf.so.1", "lib/libc.so.7", "lib/libsys.so.7",
                   "usr/sbin/acpiconf"]
# Lines of the output of acpiconf -i 0 (BAT0).
BATTERY_ACPICONF = ["Design capacity:\t4000 mAh", "Model number:\t\tMXH0",
                    "State:\t\t\tdischarging", "Remaining capacity:\t50%",
                    "Remaining time:\t\t1:54",
                    "Present rate:\t\t1000 mA (11800 mW)"]


def _battery(cfg: Config, node: Node, log) -> int:
    """Check the batteries and the AC adapter of the ACPI service.

    QEMU has no battery. The node starts again with an SSDT of two batteries,
    a battery that is not present, and an AC adapter (aml.py). The values of
    hw.acpi and of apm(8) must agree with BATTERY_EXPECT, and the ioctls of
    /dev/acpi with harness/guest/battery. The FreeBSD programs acpiconf and
    upower.c (the calls of UPower) run on the shim. Without the SSDT,
    hw.acpi must not exist and apm must fail. Return the number of failures.
    """
    failures = 0

    def check(title: str, ok: bool, output: str) -> None:
        nonlocal failures
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n{output}\n")

    table = node.machine.run_dir / "battery.aml"
    table.write_bytes(aml.battery_ssdt_body())
    node.machine.stop()
    try:
        node.start(extra=["-acpitable", "sig=SSDT,rev=2,oem_id=MXH,"
                          f"oem_table_id=BATTERY,data={table}"])
        for name, want in BATTERY_EXPECT:
            result = node.run(f"sysctl -n {name}")
            got = result.output.strip()
            check(f"{name} is {want}", result.ok and got == want, got)
        for option, want in BATTERY_APM:
            result = node.run(f"apm {option}")
            got = result.output.strip()
            check(f"apm {option} gives {want}", result.ok and got == want, got)
        result = node.run("apm")
        check("apm shows the remaining life and time",
              result.ok and "Remaining battery life: 67%" in result.output
              and "Remaining battery time: 3:55:00" in result.output
              and "AC Line status: off-line" in result.output, result.output)
        failures += _guest_checks(cfg, node, log, "battery", BATTERY_CHECKS)
        root = freebsd.sysroot(cfg)
        with tempfile.TemporaryDirectory() as tmp:
            upower = Path(tmp, "mxh_upower")
            freebsd.compile(cfg, [cfg.repo / "harness" / "guest" / "battery" / "upower.c"],
                            upower, [])
            tgz = Path(tmp, "mxh_acpiconf.tgz")
            with tarfile.open(tgz, "w:gz", format=tarfile.USTAR_FORMAT) as tar:
                for name in BATTERY_FREEBSD:
                    tar.add(root / name, arcname=name)
            node.push([tgz, upower], "/tmp")
        node.run_checked("mkdir -p /compat/freebsd && cd /compat/freebsd && "
                         "gzip -dc /tmp/mxh_acpiconf.tgz | tar -xf - && "
                         "rm /tmp/mxh_acpiconf.tgz")
        result = node.run("/compat/freebsd/usr/sbin/acpiconf -i 0")
        check("the FreeBSD acpiconf -i 0 shows BAT0",
              result.ok and all(line in result.output for line in BATTERY_ACPICONF),
              result.output)
        result = node.run("/tmp/mxh_upower; s=$?; rm /tmp/mxh_upower; exit $s")
        check("a FreeBSD program finds and reads the batteries as UPower does",
              result.ok and "ok" in result.output, result.output)
    finally:
        node.machine.stop()
        node.start()
    result = node.run("sysctl hw.acpi; apm")
    check("without a battery, hw.acpi does not exist and apm fails",
          not result.ok and "Remaining" not in result.output, result.output)
    return failures


# The FreeBSD programs of harness/guest/fbsd (docs/freebsd-compat.md). The
# host compiles each one static and dynamic against FreeBSD 15 (freebsd.py).
FBSD_PROGRAMS = ["hello", "misc", "proc", "signal", "sock", "thread", "tty", "kq", "calls",
                 "ctors", "inotify", "avx"]
# FBSD_PROGRAMS that the host also compiles as PIE (linked at 0).
FBSD_PIE = ["ctors"]
# More compiler flags of some FBSD_PROGRAMS. Only "thread" uses libthr: it
# puts its own function between the signal trampoline and a handler.
FBSD_FLAGS = {"thread": ["-pthread"], "tty": ["-lutil"]}

# More checks of the fbsd suite: a title and a command. The FreeBSD files
# are in /compat/freebsd.
FBSD_COMMANDS = [
    ("the FreeBSD dynamic linker started as a program runs a dynamic program",
     "/compat/freebsd/libexec/ld-elf.so.1 /tmp/fbsd/hello_dyn"),
    ("the FreeBSD sh runs FreeBSD programs from /compat/freebsd",
     "/compat/freebsd/bin/sh -c 'echo one; /bin/echo two; ls -d /compat/freebsd/bin'"
     " > /tmp/fbsd/sh.out && cat /tmp/fbsd/sh.out && "
     "printf 'one\\ntwo\\n/compat/freebsd/bin\\n' | cmp - /tmp/fbsd/sh.out"),
    # An absolute symbolic link in /compat/freebsd (/usr/local/bin/firefox)
    # points into /compat/freebsd. The shim looks up the target there after
    # the lookup of VFS fails; its second PM_EXEC used the message of the
    # reply to the first one and failed with EFAULT.
    ("execve of an absolute symbolic link in /compat/freebsd runs its target "
     "in /compat/freebsd",
     "/compat/freebsd/bin/sh -c '"
     "set -e; cp /bin/echo /libexec/mxh_echo; ln -sf /libexec/mxh_echo /bin/mxh_echo; "
     "test -f /compat/freebsd/libexec/mxh_echo; test -L /compat/freebsd/bin/mxh_echo; "
     "test \"$(/bin/mxh_echo link ok)\" = \"link ok\"; rm /bin/mxh_echo /libexec/mxh_echo; "
     "echo exec link ok'"),
    # In a FreeBSD program, /usr/bin/tar and the other names find the
    # FreeBSD programs in /compat/freebsd first.
    ("FreeBSD tar and find copy a directory tree; grep, sed, awk, sort and "
     "xargs work on the result",
     "/compat/freebsd/bin/sh -c '"
     "set -e; cd /tmp/fbsd; rm -rf a b t.tgz; mkdir -p a/x/y b; "
     "for i in 1 2 3 4 5; do echo file $i > a/x/y/f$i; done; "
     "ln -s y/f1 a/x/l; tar -czf t.tgz a; tar -xzf t.tgz -C b; "
     "(cd a && find . | sort) > l1; (cd b/a && find . | sort) > l2; cmp l1 l2; "
     "test $(find b -type f | grep -c f) -eq 5; "
     "test \"$(readlink b/a/x/l)\" = y/f1; "
     "test \"$(find b -name f3 | xargs cat | sed s/file/F/)\" = \"F 3\"; "
     "test $(cat b/a/x/y/f* | awk \"{ s += \\$2 } END { print s }\") -eq 15; "
     "echo tree ok'"),
    # wc, head and tail start Casper: pdfork, socketpair, and sockets and
    # process descriptors in SCM_RIGHTS.
    ("FreeBSD wc, head and tail run with Casper; cut, tr, uniq, diff and cmp "
     "work",
     "/compat/freebsd/bin/sh -c '"
     "set -e; cd /tmp/fbsd; printf \"b x\\na y\\na y\\nc z\\n\" > w; "
     "set -- $(wc w); test $1 -eq 4 && test $2 -eq 8 && test $3 -eq 16; "
     "test \"$(head -1 w)\" = \"b x\"; test \"$(tail -1 w)\" = \"c z\"; "
     "set -- $(tail -n 3 w | uniq | wc -l); test $1 -eq 2; "
     "test \"$(cut -d, -f1 w | cut -c3 | tr xyz XYZ | head -1)\" = X; "
     "head -2 w > w2; if cmp -s w w2 || diff w w2 > /dev/null; then exit 1; fi; "
     "echo casper ok'"),
]


def _fbsd(cfg: Config, node: Node, log) -> int:
    """Compile FBSD_PROGRAMS on the host, put the FreeBSD files on the node,
    and run each program with arguments of different lengths (the stack
    of the program then has each alignment). Then run FBSD_COMMANDS."""
    out = cfg.state / "fbsd"
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    failures = 0
    built = []
    for name in FBSD_PROGRAMS:
        source = cfg.guest_dir / "fbsd" / f"{name}.c"
        variants = [("_static", ["-static"]), ("_dyn", [])]
        if name in FBSD_PIE:
            variants.append(("_pie", ["-fPIE", "-pie"]))
        for suffix, flags in variants:
            try:
                freebsd.compile(cfg, [source], out / f"{name}{suffix}",
                                flags + FBSD_FLAGS.get(name, []))
                built.append(out / f"{name}{suffix}")
            except HarnessError as e:
                log(f"FAIL  compile {name}{suffix}\n{e}\n")
                failures += 1
    freebsd.install(cfg, node)
    node.run_checked("rm -rf /tmp/fbsd && mkdir /tmp/fbsd")
    node.push(built, "/tmp/fbsd")
    for path in built:
        result = _run_guest_check(node, "/tmp/fbsd",
                                  f"./{path.name} && ./{path.name} a && ./{path.name} ab")
        failures += not result.ok
        log(f"{'PASS' if result.ok else 'FAIL'}  FreeBSD program {path.name}\n"
            f"{result.output}\n")
    for title, command in FBSD_COMMANDS:
        result = _run_guest_check(node, "/tmp/fbsd", command)
        failures += not result.ok
        log(f"{'PASS' if result.ok else 'FAIL'}  {title}\n{result.output}\n")
    return failures


# Checks of the libraries for LXQt in harness/guest/libs.
LIBS_CHECKS = [
    ("libffi: calls, structures, variadic calls and closures",
     "test -f /usr/lib/pkgconfig/libffi.pc && cc -o ffi ffi.c -lffi",
     "./ffi"),
    ("xcb-util 0.4: util, image, keysyms, render-util, icccm and ewmh",
     "for p in xcb-util xcb-image xcb-keysyms xcb-renderutil xcb-icccm xcb-ewmh; "
     "do test -f /usr/X11R7/lib/pkgconfig/$p.pc || exit 1; done && "
     "cc -I/usr/X11R7/include -o xcbutil xcbutil.c -L/usr/X11R7/lib "
     "-Wl,-rpath,/usr/X11R7/lib -lxcb-util -lxcb-image -lxcb-keysyms "
     "-lxcb-render-util -lxcb-icccm -lxcb-ewmh -lxcb-render -lxcb-shm -lxcb "
     "-lXau -lXdmcp",
     "./xcbutil"),
    ("libxkbcommon: compile the us keymap and translate keys",
     "for p in xkbcommon xkbcommon-x11; "
     "do test -f /usr/X11R7/lib/pkgconfig/$p.pc || exit 1; done && "
     "cc -I/usr/X11R7/include -o xkbcommon xkbcommon.c -L/usr/X11R7/lib "
     "-Wl,-rpath,/usr/X11R7/lib -lxkbcommon -lxkbcommon-x11 -lxcb-xkb -lxcb "
     "-lXau -lXdmcp",
     "./xkbcommon"),
    ("GLib 2.90 (port): main loop, poll, thread pool, GObject, GRegex, GIO "
     "and child processes",
     "test -f /usr/X11R7/lib/pkgconfig/glib-2.0.pc && L=/usr/X11R7/lib && "
     "cc -o glib glib.c -I/usr/X11R7/include/glib-2.0 -I$L/glib-2.0/include "
     "-L$L -Wl,-rpath,$L -Wl,-rpath-link,$L -lgio-2.0 -lgobject-2.0 -lglib-2.0",
     "./glib"),
    ("D-Bus 1.16 (port): a session bus; libdbus (dbus-send) and GDBus (gdbus) "
     "call the bus with EXTERNAL authentication (LOCAL_PEEREID)",
     "test -x /usr/X11R7/bin/dbus-daemon && mkdir -p /var/lib/dbus && "
     "/usr/X11R7/bin/dbus-uuidgen --ensure",
     "PATH=/usr/X11R7/bin:$PATH dbus-run-session -- sh -c '"
     "dbus-send --session --print-reply --dest=org.freedesktop.DBus "
     "/org/freedesktop/DBus org.freedesktop.DBus.ListNames && "
     "gdbus call --session --dest org.freedesktop.DBus "
     "--object-path /org/freedesktop/DBus --method org.freedesktop.DBus.GetId'"),
]

# The checks of the himem suite. Each needs more than 4 GB of memory.
HIMEM_CHECKS = [
    ("processes use physical memory above 4 GB",
     "cc -o himem himem.c", "./himem"),
]

# The checks of harness/guest/regress. Each check shows the root cause of an
# issue that was found and fixed. The commands run as root.
REGRESS_CHECKS = [
    ("the memory statistics of VM are fast: the buffer cache of UFS asks for "
     "them for each new buffer",
     "cc -o vm_info_stats vm_info_stats.c -lsys -ltimers", "./vm_info_stats"),
    ("memory below 16 MB stays free for ISA DMA after the boot (the floppy "
     "driver needs 128 KB of it)",
     "cc -o lower16m lower16m.c", "./lower16m"),
    ("poll(2) reports POLLHUP on a pipe whose other end is closed, also with "
     "events 0 and while poll waits (libc made poll with select, which has no "
     "hang-up)",
     "cc -o poll_hup poll_hup.c -lpthread", "./poll_hup"),
    ("poll gives POLLHUP and kqueue gives EV_EOF on a socket whose peer has "
     "gone (the socket drivers had no hang-up test)",
     "cc -o sock_hup sock_hup.c -lpthread", "./sock_hup"),
    ("fsck repairs an ext2 file system that is not clean, with the type "
     "\"ext2\" of /etc/fstab",
     "true", "sh fsck_ext2.sh"),
    ("/proc/interrupts shows the IRQ hooks of the kernel with the label of "
     "each service",
     "cc -o proc_interrupts proc_interrupts.c", "./proc_interrupts"),
    ("mkdir and mkfifo give EEXIST on a mount point (devfs, procfs), \".\" "
     "and \"..\"",
     "cc -o mkdir_mountpoint mkdir_mountpoint.c", "./mkdir_mountpoint"),
    ("fcntl(F_CLOSEM) and closefrom() close the descriptors from one that is "
     "not open, F_MAXFD gives the highest open descriptor",
     "cc -o fcntl_closem fcntl_closem.c", "./fcntl_closem"),
    ("FIONREAD has the NetBSD value and works on a pseudo terminal, a pipe, "
     "a file and a UNIX socket",
     "cc -o fionread fionread.c -lutil", "./fionread"),
    ("a UNIX socket goes to a different process in SCM_RIGHTS over a UNIX "
     "socket, and a socket in flight closes when its receiver closes",
     "cc -o uds_pass_socket uds_pass_socket.c", "./uds_pass_socket"),
    ("FreeBSD binary compatibility, step 0: a static FreeBSD program runs "
     "with the shim; the FreeBSD start state and aux vector; results, "
     "errors with the carry flag, ENOSYS, the indirect call, and all "
     "registers kept through the kernel redirect",
     "cc -nostdlib -static -o fbsd_start fbsd_start.S",
     "./fbsd_start && ./fbsd_start a && ./fbsd_start ab && ./fbsd_start abcdefghi"),
    ("sincos() and sincosf() of libm",
     "cc -Werror=implicit-function-declaration -o sincos sincos.c -lm",
     "./sincos"),
    ("the CPU time clocks: CLOCK_THREAD_CPUTIME_ID, CLOCK_PROCESS_CPUTIME_ID, "
     "pthread_getcpuclockid() and clock_getcpuclockid()",
     "cc -Werror=implicit-function-declaration -o cputime_clocks "
     "cputime_clocks.c -lpthread", "./cputime_clocks"),
    ("the C11 headers <stdalign.h> and <stdnoreturn.h> are installed, and "
     "<assert.h> defines static_assert",
     "cc -std=c11 -o c11_headers c11_headers.c", "./c11_headers"),
    ("alloca() with -std=c11 is the built-in of the compiler, not the "
     "libc function that breaks the stack frame of its caller",
     "cc -std=c11 -O2 -o alloca_c11 alloca_c11.c", "./alloca_c11"),
    ("dlclose(): an atexit() handler of the unloaded object runs at "
     "dlclose, and exit() does not call into the unmapped object",
     "cc -shared -fPIC -o dlclose_atexit_mod.so dlclose_atexit_mod.c && "
     "cc -o dlclose_atexit dlclose_atexit.c", "./dlclose_atexit"),
    ("<float.h> defines the C11 macros FLT_DECIMAL_DIG, DBL_DECIMAL_DIG, "
     "LDBL_DECIMAL_DIG, the TRUE_MIN and the HAS_SUBNORM values",
     "cc -std=c11 -D_POSIX_C_SOURCE=200809L -o c11_float c11_float.c",
     "./c11_float"),
    ("pthread_mutex_timedlock(): a held mutex gives ETIMEDOUT at the time "
     "limit, a bad time EINVAL, and the other waiters still get the mutex",
     "cc -Werror=implicit-function-declaration -o mutex_timedlock "
     "mutex_timedlock.c -lpthread", "./mutex_timedlock"),
    ("process-shared mutexes and condition variables: two processes share "
     "a mutex and a condition variable (WAITADDR of the kernel), with "
     "timed waits, timed locks and trylock",
     "cc -Werror=implicit-function-declaration -o pthread_pshared "
     "pthread_pshared.c -lpthread", "./pthread_pshared"),
    ("the input server gives evdev devices (/dev/input/eventN): the ioctls of "
     "libevdev, EVIOCGRAB with an int value (_IOWINT), one open at a time",
     "cc -o evdev evdev.c", "./evdev"),
    ("SA_SIGINFO: the handler gets si_signo, si_code, si_pid and si_uid "
     "of kill(), and si_addr of SIGSEGV, SIGBUS and SIGFPE",
     "cc -o siginfo siginfo.c", "./siginfo"),
    ("memfd seals: F_ADD_SEALS and F_GET_SEALS; F_SEAL_SHRINK, "
     "F_SEAL_GROW and F_SEAL_SEAL stop changes of the size and new seals",
     "cc -o memfd_seals memfd_seals.c", "./memfd_seals"),
    ("reallocarray() is declared in the default name space of <stdlib.h> "
     "(POSIX.1-2024), not only with _OPENBSD_SOURCE, and gives ENOMEM on an "
     "overflow of the size",
     "cc -Werror=implicit-function-declaration -o reallocarray reallocarray.c",
     "./reallocarray"),
    ("a call that a caught signal interrupts starts again after a handler "
     "with SA_RESTART (read of a pipe or a socket, waitpid); EINTR without "
     "it and for select (VFS and PM did not look at SA_RESTART)",
     "cc -o sa_restart sa_restart.c", "./sa_restart"),
    ("a mount through a link to a block device keeps the name of the "
     "link in the mount table (the lookup of VFS wrote into the name)",
     "true", "sh mount_symlink.sh"),
    ("the restart of a service ends after the services that need it are "
     "started again (sshd after a restart of the network)",
     "true", "sh rc_restart.sh"),
    ("mount with only a mount point or only a device takes the rest from "
     "/etc/fstab, also for a file system with the option noauto",
     "true", "sh mount_fstab.sh"),
    ("a mount with a source that is a name for the file server and not a "
     "block device (MS_SOURCE): the server and the mount table get the name; "
     "without the flag, or with a server that uses no names, ENOENT or "
     "ENOTBLK",
     "cc -static -D_MINIX_SYSTEM=1 -o mount_source_fs mount_source_fs.c "
     "-lfsdriver -lsys && cc -o mount_source mount_source.c",
     "sh mount_source.sh"),
    ("one file server has several mounts: files with equal inode numbers, "
     "rename between mounts, nested, busy and many mounts, and the end of the "
     "server (VFS found the mount only from the endpoint of the server); "
     "the server ends during a mount and with many callers in the kernel "
     "queue (the mount kept the vmnt locked; clear_ipc left a queue link)",
     "cc -static -D_MINIX_SYSTEM=1 -o multi_mount_fs multi_mount_fs.c "
     "-lfsdriver -lsys && cc -o multi_mount multi_mount.c",
     "sh multi_mount.sh"),
    ("the system holds 900 mounts at the same time, and frees them when the "
     "file server ends (the mount tables had 256 entries)",
     "cc -static -D_MINIX_SYSTEM=1 -o multi_mount_fs multi_mount_fs.c "
     "-lfsdriver -lsys && cc -o multi_mount multi_mount.c",
     "sh mount_many.sh"),
    ("devfs shows a node only for a device that a driver serves, with its "
     "FreeBSD name: a node comes when the driver starts and goes when it "
     "stops (/dev had the ~550 nodes of MAKEDEV)",
     "true", "sh devfs.sh"),
    ("lsblk lists the disks and partitions of devfs in a tree, with the "
     "sizes, the MBR types, the file systems and the mount points (the "
     "mount point comes from st_dev, not from the name of the mount)",
     "true", "sh lsblk.sh"),
    ("the time-outs of select() and kevent() end in time, also in "
     "several processes at a time (a VFS worker thread set an alarm of "
     "its own, which went to the worker)",
     "cc -o vfs_timeout vfs_timeout.c", "./vfs_timeout"),
    ("a core file has all memory regions of the process, also more than "
     "100, and its stack (VFS put at most 100 regions into a core file)",
     "cc -o core_regions core_regions.c", "./core_regions"),
    ("each undefined symbol of the intel Xorg driver is defined by Xorg, "
     "a library or a server module (the SNA code is in the module)",
     "true", "sh xdrv_symbols.sh"),
    ("fstat of a cloned character device (/dev/ptmx) gives the device "
     "number, mode, owner and group of the node that was opened",
     "cc -o clone_fstat clone_fstat.c", "./clone_fstat"),
    ("sched_yield() returns in a module that brings libpthread with "
     "dlopen() (the stub path of libpthread called itself for ever)",
     "cc -shared -fPIC -o dlpthread_mod.so dlpthread_mod.c -lpthread && "
     "cc -o dlpthread_yield dlpthread_yield.c", "./dlpthread_yield"),
    ("ptrace(T_GETDATA) and ptrace(T_SETDATA) move a whole long (the "
     "upper 32 bits were lost on amd64, and trace(1) failed)",
     "cc -o ptrace_word ptrace_word.c", "./ptrace_word"),
    ("trace(1) traces a program",
     "true", "trace -o /tmp/trace.out true && grep -q exit /tmp/trace.out"),
    ("a select reply from a socket driver does not stop VFS while a "
     "different select call is starting",
     "cc -o select_race select_race.c", "./select_race"),
    ("a program that links with libsys but is not a system service exits "
     "with its status",
     "cc -static -o libsys_exit libsys_exit.c -lsys", "./libsys_exit"),
    ("a process that opens /dev/mem can use the I/O ports",
     "cc -o devmem_io devmem_io.c", "./devmem_io"),
    ("a core dump keeps each page at the offset of its program header",
     "cc -o core_layout core_layout.c", "./core_layout"),
    ("Ctrl+Z and Ctrl+C send SIGTSTP and SIGINT to the foreground process group",
     "cc -o tty_fgpgrp tty_fgpgrp.c -lutil", "./tty_fgpgrp"),
    ("a job in the background stops when it reads the terminal (SIGTTIN) "
     "or writes it with TOSTOP (SIGTTOU)",
     "cc -o job_ttin job_ttin.c -lutil", "./job_ttin"),
    ("the master side of a pseudo-terminal gives the output that the slave "
     "side wrote before its last close, then EOF",
     "cc -o pty_drain pty_drain.c -lutil", "./pty_drain"),
    ("kern.proc gives the foreground group of the terminal (p_tpgid)",
     "cc -o job_tpgid job_tpgid.c -lutil", "./job_tpgid"),
    ("getrusage gives the user time after more than 4.3 seconds of CPU time",
     "cc -o rusage_long rusage_long.c", "./rusage_long"),
    ("setpgid of a child after exec gives EACCES",
     "cc -o job_setpgid job_setpgid.c", "./job_setpgid"),
    ("a process whose main thread exited is not stopped",
     "cc -o job_thread_exit job_thread_exit.c -lpthread", "./job_thread_exit"),
    ("a caught signal does not start again a main thread that called "
     "pthread_exit(3)",
     "cc -o leader_exit_signal leader_exit_signal.c -lpthread",
     "./leader_exit_signal"),
    ("a process with threads has one entry in the process lists of MIB, "
     "and procfs lists it",
     "cc -o proc_threads proc_threads.c -lpthread", "./proc_threads"),
    ("the end of a thread that waits with a time-out removes its timer "
     "from PM",
     "cc -o thread_end_timer thread_end_timer.c -lpthread",
     "./thread_end_timer"),
    ("a process that sends a signal to itself runs the handler before the call "
     "returns, and keeps its registers, its mask and its floating point state",
     "cc -O2 -o sig_self sig_self.c -lpthread", "./sig_self"),
    ("sigsuspend(2) lets two signals through, and each handler calls PM at "
     "once", "cc -O2 -o sig_suspend_two sig_suspend_two.c",
     "./sig_suspend_two"),
    ("two signals that a sigreturn(2) lets through get correct signal frames",
     "cc -O2 -o sig_return_two sig_return_two.c", "./sig_return_two"),
    ("a signal handler starts with a clean FPU state, and the interrupted "
     "code keeps its FPU state (posix test79 waited forever)",
     "cc -O1 -o sig_fpu_clean sig_fpu_clean.c", "./sig_fpu_clean"),
    ("a program can have 500 threads at the same time (the process tables had "
     "256 slots)",
     "cc -o thread_many thread_many.c -lpthread", "./thread_many"),
    ("the system holds 2500 processes at the same time (the process tables had "
     "1024 slots)",
     "cc -o procs_many procs_many.c", "./procs_many"),
    ("a service starts with threads when root uses all process slots that it "
     "can get (root could take all slots)",
     "cc -static -D_MINIX_SYSTEM=1 -o svc_threads svc_threads.c -lsys "
     "-lpthread && cc -o procs_full procs_full.c", "./procs_full $PWD"),
    ("stop signals stop a process, and SIGCONT continues it",
     "cc -o job_stop job_stop.c", "./job_stop"),
    ("poll(2) of a pseudo-terminal reports POLLIN only with data (VFS "
     "handles the select replies of the driver in order)",
     "cc -o pty_poll_ready pty_poll_ready.c -lutil",
     "./pty_poll_ready 5 echo"),
    ("calls to VFS of processes on all CPUs take at most 4 times as long as "
     "in one process (a thread of VFS parks for its turn)",
     "cc -O2 -o vfs_turn vfs_turn.c", "./vfs_turn"),
    ("VFS keeps the order of its messages when a thread of VFS waits some "
     "seconds for its CPU",
     "cc -O2 -o vfs_late_thread vfs_late_thread.c", "./vfs_late_thread"),
    ("a thread makes threads while the main thread of the process is in a "
     "call of VFS (the new thread got the call of the main thread)",
     "cc -O2 -o vfs_thread_call vfs_thread_call.c -lpthread",
     "./vfs_thread_call"),
    ("calls to VFS that run at the same time on several CPUs keep the open "
     "files, their counts and the locks of the vnodes correct",
     "cc -O2 -o vfs_shared vfs_shared.c -lpthread", "./vfs_shared"),
    ("messages and copies of processes on several CPUs, which the kernel "
     "handles at the same time, go to the correct process",
     "cc -O2 -o ipc_shared ipc_shared.c", "./ipc_shared"),
    ("lookups that run at the same time on several CPUs keep the vnodes, the "
     "file sizes and the references of the file system correct",
     "cc -O2 -o vfs_names vfs_names.c", "./vfs_names"),
    ("stat and fstat never give a name or an attribute that is older than a "
     "change (VFS keeps them, and a reply can be older than a change)",
     "cc -O2 -o vfs_cache vfs_cache.c", "./vfs_cache"),
    ("processes that wait for a disk in a file on a disk in a file leave worker "
     "threads of VFS for the drivers of the two disks",
     "cc -O2 -o vfs_nested vfs_nested.c", "sh vfs_nested.sh"),
    ("requests that a file system does at the same time get their own correct "
     "replies", "cc -O2 -o fs_parallel fs_parallel.c",
     "mkdir -p /usr/tmp/fs_parallel && ./fs_parallel /usr/tmp/fs_parallel 8 && "
     "rmdir /usr/tmp/fs_parallel"),
    ("a file system can call VFS while threads of VFS wait for its reply "
     "(the kernel gave the call to a thread that waited for the reply)",
     "cc -O2 -o vfs_callback vfs_callback.c", "./vfs_callback"),
    ("a socket driver can exit while processes make and close its sockets "
     "(VFS answered a process while the thread of its call still ran)",
     "cc -O2 -o uds_exit uds_exit.c", "sh uds_exit.sh calls"),
    ("a socket driver can exit at the same time as processes with open "
     "sockets (VFS stopped the wait of a thread that had its reply)",
     "cc -O2 -o uds_exit uds_exit.c", "sh uds_exit.sh exits"),
    ("dhcpcd listens on a new socket after the service uds starts again, and "
     "does not use the CPU all the time (accept failed with EIO forever)",
     "cc -o dhcpcd_socket dhcpcd_socket.c", "sh dhcpcd_socket.sh"),
    ("IPC affinity moves at most one user process to the CPU of a server",
     "cc -o ipc_guest ipc_guest.c", "./ipc_guest"),
    ("Ctrl+C stops the command of an interactive sh",
     "cc -o tty_intr_shell tty_intr_shell.c -lutil", "./tty_intr_shell /bin/sh"),
    ("Ctrl+C stops the command of an interactive ksh",
     "cc -o tty_intr_shell tty_intr_shell.c -lutil", "./tty_intr_shell /bin/ksh"),
    ("Ctrl+Z stops the job of an interactive sh, and fg continues it",
     "cc -o tty_intr_shell tty_intr_shell.c -lutil",
     "./tty_intr_shell /bin/sh jobs"),
    ("Ctrl+Z stops the job of an interactive ksh, and fg continues it",
     "cc -o tty_intr_shell tty_intr_shell.c -lutil",
     "./tty_intr_shell /bin/ksh jobs"),
    ("the native C++ compiler and libc++ support C++17",
     "c++ -std=c++17 -o cxx17 cxx17.cpp", "./cxx17"),
    ("static programs call the .init_array and .fini_array functions",
     "cc -static -o init_array_static init_array.c",
     "rm -f fini.static && ./init_array_static fini.static && grep -q fini fini.static"),
    ("dynamic programs and shared libraries call the .init_array functions",
     "cc -shared -fPIC -o libinitarray.so initarraylib.c && "
     "cc -DWITH_LIB -o init_array_dyn init_array.c -L. -linitarray",
     "rm -f fini.dyn && LD_LIBRARY_PATH=. ./init_array_dyn fini.dyn && grep -q fini fini.dyn"),
    ("madvise and posix_madvise accept the advice and keep the data",
     "cc -o madvise madvise.c", "./madvise"),
    ("aligned_alloc and timespec_get (C11) are in libc",
     "cc -std=c11 -o c11_libc c11_libc.c", "./c11_libc"),
    ("C++ programs can include <signal.h> and <unistd.h> together",
     "c++ -o siglist_cxx siglist_cxx.cpp", "./siglist_cxx"),
    ("posix_fallocate is in libc and checks its arguments",
     "cc -o posix_fallocate posix_fallocate.c", "./posix_fallocate"),
    ("fchmodat is in libc; fchmodat with AT_SYMLINK_NOFOLLOW and lchmod change a link "
     "(the chmod request had no flag for a link)",
     "cc -o fchmodat fchmodat.c", "./fchmodat"),
    ("the *at calls start a relative path in the directory of the descriptor",
     "cc -o at_calls at_calls.c", "./at_calls"),
    ("open obeys O_DIRECTORY and O_NOFOLLOW, and lchown changes a link",
     "cc -o open_types open_types.c", "./open_types"),
    ("clock_nanosleep sleeps for an interval or until a time on a clock",
     "cc -o clock_nanosleep clock_nanosleep.c", "./clock_nanosleep"),
    ("a session leader without a terminal sends no SIGHUP when it exits",
     "cc -o setsid_hup setsid_hup.c -lutil", "./setsid_hup"),
    ("sh: arithmetic expansion knows the POSIX operators (=, +=, ? :)",
     "true", "sh sh_arith.sh"),
    ("the hard links of the base system are hard links on the disk",
     "true", "sh image_hardlinks.sh"),
    ("/, /usr and /home of the disk image are UFS2 that the ufs service "
     "accepts (makefs put the superblock of UFS2 at the place of UFS1)",
     "true", "sh ufs_root.sh"),
    ("the server of the root file system reads and writes a block device "
     "that is not mounted, also parts of a sector (the ufs service gave EINVAL)",
     "true", "sh root_bdev.sh"),
    ("sh: wait gives the status of a background job that ended",
     "true", "sh sh_wait.sh"),
    ("backup(1) copies files with paths longer than 255 bytes",
     "true", "sh backup_longpath.sh"),
    ("kern.cp_time gives the ticks of each CPU, and no other CPU",
     "cc -o cp_time cp_time.c", "./cp_time"),
    ("sh(1) drops privileges with PS1 in the environment",
     "cc -o sh_ps1 sh_ps1.c && chmod 4755 sh_ps1 && chmod 755 .",
     "su bin -c ./sh_ps1"),
    ("exec maps the dynamic linker at its load address (AT_BASE)",
     "cc -o dynamic dynamic.c", "./dynamic"),
    ("exec accepts a program header table after byte 512",
     "cc -o phdrs phdrs.c", "./phdrs"),
    ("RLIMIT_CORE 0 gives no core file",
     "cc -o rlimit_core rlimit_core.c", "./rlimit_core"),
    ("VM uses no free page for a read fault on a present page",
     "cc -o vm_readfault vm_readfault.c", "./vm_readfault"),
    ("VM keeps a memory reserve for system processes",
     "cc -o memreserve memreserve.c", "./memreserve"),
    ("VM continues after a signal ends processes that wait for a page or a mapping "
     "of a file (VM answered a process that did not exist)",
     "cc -o fault_kill fault_kill.c", "./fault_kill 12"),
    ("processes end at all points of their page faults, and VM frees their pages",
     "cc -o vm_exit_fault vm_exit_fault.c", "./vm_exit_fault 12"),
    ("page faults of 4 processes give each its own pages",
     "cc -O2 -o vm_parallel_fault vm_parallel_fault.c", "./vm_parallel_fault 32"),
    ("a fork gives the child the pages of one time, while a thread writes to them",
     "cc -O -o vm_fork_fault vm_fork_fault.c -lpthread", "./vm_fork_fault 5"),
    ("system calls of threads work while a different thread forks",
     "cc -O -o thread_fork_calls thread_fork_calls.c -lpthread",
     "./thread_fork_calls 3"),
    ("CPUs that stop processes on the same CPU at the same time stop all of them",
     "cc -O -o vm_stop_race vm_stop_race.c -lpthread", "./vm_stop_race 5"),
    ("CPUs that end the park of the same thread at the same time end it one time",
     "cc -O -o park_race park_race.c -lpthread", "./park_race 5"),
    ("threads that write to the same new page at the same time lose no word",
     "cc -O -o vm_space_race vm_space_race.c -lpthread", "./vm_space_race 5"),
    ("threads that change the protection of their pages at the same time",
     "cc -O -o vm_protect_race vm_protect_race.c -lpthread", "./vm_protect_race 5"),
    ("a mapping of 256 GB with few pages works, and keeps its pages when parts go",
     "cc -o vm_sparse_map vm_sparse_map.c", "./vm_sparse_map"),
    ("mmap of a file on a file system without a device (builtin peek)",
     "cc -o peek peek.c", "./peek"),
    ("the dynamic linker calls C code with an aligned stack (lazy binding)",
     "cc -shared -fPIC -o liblazybind.so lazybindlib.c && "
     "cc -o lazybind lazybind.c -L. -llazybind",
     "LD_LIBRARY_PATH=. ./lazybind"),
    ("minix_stack_fill(3) makes a correct exec stack frame",
     "cc -o stack_aux stack_aux.c", "./stack_aux"),
    ("a process that wakes up preempts a process with a lower priority",
     "cc -o wakeup_preempt wakeup_preempt.c", "./wakeup_preempt"),
    ("recv(2) of zero bytes on an empty UNIX domain stream socket",
     "cc -o uds_recv0 uds_recv0.c", "./uds_recv0"),
    ("close(2) of a socket ends before the next call of the process",
     "cc -o socket_close socket_close.c", "./socket_close"),
    ("arc4random(3) gets a new key in the child of fork(2)",
     "cc -o arc4random_fork arc4random_fork.c", "./arc4random_fork"),
    ("fdatasync(2), fsync_range(2), msync(2) and rasctl(2) are in libc",
     "cc -o sync_calls sync_calls.c", "./sync_calls"),
    ("get_minix_kerninfo(3) in an early constructor of a static program",
     "cc -static -o kerninfo_ctor kerninfo_ctor.c", "./kerninfo_ctor"),
    ("pselect(2) and pollts(2) set the signal mask without a race",
     "cc -o pselect pselect.c", "./pselect"),
    ("the DNS resolver of libc gets an answer and times out",
     "cc -o resolver resolver.c", "./resolver"),
    ("System V message queues",
     "cc -o msgqueue msgqueue.c", "./msgqueue"),
    ("POSIX message queues",
     "cc -o mqueue mqueue.c", "./mqueue"),
    ("eventfd(2): a counter, the semaphore mode, waits, signals and select",
     "cc -o eventfd eventfd.c", "./eventfd"),
    ("sigqueue(2): a signal carries a value to a handler of SA_SIGINFO",
     "cc -o sigqueue sigqueue.c", "./sigqueue"),
    ("POSIX asynchronous I/O",
     "cc -o aio aio.c", "./aio"),
    ("POSIX asynchronous I/O, static program",
     "cc -static -o aio-static aio.c", "./aio-static"),
    ("the scheduler moves busy processes between CPUs while other "
     "processes preempt them (sched_proc() changed the CPU of a process "
     "that the old CPU had put on its run queue again)",
     "cc -o sched_move sched_move.c", "./sched_move"),
    ("kqueue and kevent",
     "cc -o kqueue kqueue.c", "./kqueue"),
    ("kqueue file, process and signal events",
     "cc -o kqueue_notes kqueue_notes.c", "./kqueue_notes"),
    ("kqueue user events (EVFILT_USER), also from a different thread",
     "cc -o kqueue_user kqueue_user.c -lpthread", "./kqueue_user"),
    ("kqueue: EVFILT_EMPTY and EV_CLEAR on a UNIX domain socket",
     "cc -o kq_empty kq_empty.c", "./kq_empty"),
    ("inotify(7): watches of files and directories, and their events",
     "cc -o inotify inotify.c", "./inotify"),
    ("VFS lookups of one directory from many processes, with an inotify watch",
     "cc -o lookup_held lookup_held.c", "./lookup_held"),
    ("socketpair(2) of AF_UNIX datagram sockets",
     "cc -o socketpair_dgram socketpair_dgram.c", "./socketpair_dgram"),
    ("issetugid(2) after a change of a user or group ID",
     "cc -o issetugid issetugid.c", "./issetugid"),
    ("sockets in flight in SCM_RIGHTS do not take all the sockets of UDS",
     "cc -o uds_inflight uds_inflight.c", "./uds_inflight"),
    ("mmap(2) of a file checks the access mode; a fixed address is aligned",
     "cc -o mmap_access mmap_access.c", "./mmap_access"),
    ("a process maps more distinct files than OPEN_MAX (the descriptor "
     "table of VM in VFS had OPEN_MAX entries)",
     "cc -o mmap_many_files mmap_many_files.c", "./mmap_many_files"),
    ("the system-wide tables hold as many files, locks, pipes, ptys, "
     "sockets, IPC objects and kqueues as a desktop needs (VFS had 2048 "
     "vnodes, 8 fcntl locks and 64 kqueues, PFS 512 pipes, PTY 32, UDS 256, "
     "SHMFS 256, IPC 10 semaphore sets)",
     "cc -o system_tables system_tables.c -lpthread", "./system_tables"),
    ("a process has thousands of descriptors, and poll, select, kqueue, "
     "FD_CLOEXEC, fork and closefrom work for them (the table had OPEN_MAX "
     "entries and poll used an fd_set of 255 bits)",
     "cc -o fd_many fd_many.c", "./fd_many"),
    ("exec takes 1.5 MB of arguments and the main thread has a stack of "
     "8 MB (ARG_MAX was 256 KB and the stack 4 MB)",
     "cc -o exec_args exec_args.c", "./exec_args"),
    ("a process has 1000 supplemental groups and the access checks of VFS "
     "and the file servers use all of them (NGROUPS_MAX was 16)",
     "cc -o groups_many groups_many.c", "./groups_many"),
    ("flock(2) gives an exclusive lock on a descriptor open only for reading "
     "(flock made a POSIX write lock, which needs write access)",
     "cc -o flock_rdonly flock_rdonly.c", "./flock_rdonly"),
    ("POSIX record locks: 100 locks at a time, a write lock becomes a read "
     "lock, and an unlock removes only the locks of the caller (the table had "
     "8 slots, and an unlock removed the locks of all processes)",
     "cc -o record_locks record_locks.c", "./record_locks"),
    ("RDFSBASE and WRFSBASE work when CPUID shows FSGSBASE, and the bases "
     "stay after switches and fork (CR4.FSGSBASE was off: FreeBSD programs "
     "got SIGILL on real computers; skips on a CPU without FSGSBASE)",
     "cc -o fsgsbase fsgsbase.c", "./fsgsbase"),
    ("a signal directly after EV_ADD of EVFILT_SIGNAL counts (the kill "
     "overtook the message of VFS to PM)",
     "cc -o kqueue_sigorder kqueue_sigorder.c", "./kqueue_sigorder"),
    ("makefs and isofs keep the Rock Ridge time stamps",
     "true", "sh isofs_times.sh"),
    ("isofs reads the target of a link only from its Rock Ridge entry, and "
     "continues to run when it refuses a target (it read 2 bytes too many, "
     "and used a null pointer)",
     "cc -o isofs_link isofs_link.c", "sh isofs_link.sh"),
    ("VFS refuses a path with the length 0 (it read the byte before its "
     "buffer)",
     "cc -o vfs_path_len0 vfs_path_len0.c", "./vfs_path_len0"),
    ("DS keeps an entry when a publish fails, and refuses an empty string "
     "and a key without a null character (it freed the data of the entry)",
     "true", "sh ds_publish.sh"),
    ("RS runs the recovery script of a service that ends while MIB waits "
     "for its reply to a sysctl (the IPC callers of the service stayed "
     "blocked, MIB too, and each program of the script waited on MIB); "
     "the first allocation of a service in a call of MIB (getpagesize() "
     "asked MIB)",
     "true", "sh svc_end.sh"),
    ("the temporary file of mail is a new file that only the user can read "
     "(mail opened a name of mktemp in /tmp as root)",
     "true", "sh mail_tmpfile.sh"),
    ("PM drops the calls of the main thread of a process that ends its "
     "threads (an assertion of PM failed)",
     "cc -o pm_exit_call pm_exit_call.c -lpthread", "./pm_exit_call"),
    ("a child has no open files when wait returns (PM told the parent before "
     "VFS closed them)",
     "cc -o wait_files wait_files.c", "./wait_files"),
    ("mprotect and the protection of mmap",
     "cc -o mprotect mprotect.c", "./mprotect"),
    ("shm_open, memfd_create and memory objects of VM",
     "cc -o shm shm.c", "./shm"),
    ("mmap of a character device (CDEV_MMAP), also of a clone device and "
     "of an object that the driver gives to the process; revoke of pages "
     "from all mappings, and a driver as the pager of an object",
     "true", "sh memobj_dev.sh"),
    ("a system service has 100 threads at the same time (a privilege "
     "structure for each thread)",
     "true", "sh svc_threads.sh"),
    ("a thread of a service can send to a service that starts later (the kernel "
     "cleared the send permission of the threads)",
     "true", "sh svc_late.sh"),
    ("a server can delay the stop of a process until the process has the reply "
     "of its call (a thread of the server can have a call that it has not "
     "handled yet)",
     "true", "sh svc_stopcall.sh"),
    ("the child of a process that gets signals during fork(2) can catch "
     "signals (PM gave the child the delay of a stop of its parent)",
     "cc -static -o fork_sigdelay fork_sigdelay.c", "./fork_sigdelay"),
    ("signals do not break the calls to PM that they come during, and no "
     "signal for sigsuspend(2) gets lost",
     "cc -Wall -o sig_calls sig_calls.c", "./sig_calls"),
    ("short calls to PM of processes on all CPUs do not wait for one thread "
     "of PM", "cc -O2 -o pm_scale pm_scale.c", "./pm_scale"),
    ("PM handles other calls during the fork and the exit of a large process",
     "cc -O2 -o pm_fork_block pm_fork_block.c", "./pm_fork_block"),
    ("the child of a fork(2) has no pending signals, and signals and exits do "
     "not break the forks that they come during",
     "cc -Wall -o fork_pending fork_pending.c -lpthread", "./fork_pending"),
    ("RS gives a static service the aux vector for its TLS (AT_PHDR)",
     "true", "sh rs_tls.sh"),
    ("the threads of VFS have the priority of VFS (threads that a "
     "service made before RS gave its scheduling to the kernel kept the "
     "priority of a user process)",
     "cc -o svc_thread_prio svc_thread_prio.c", "./svc_thread_prio"),
    ("VFS serves the calls of a service with a priority above VFS, also "
     "when the service keeps the CPU of VFS busy (the donation of a caller "
     "went only to the VFS worker that received the call, not to the "
     "worker that held the VFS lock)",
     "cc -static -D_MINIX_SYSTEM=1 -o svc_vfsprio svc_vfsprio.c -lsys "
     "-lpthread", "sh svc_vfsprio.sh"),
    ("the last close of one end of a pipe releases the waiters on the "
     "other end (EPIPE for writers, end of file for readers)",
     "cc -o pipe_end_close pipe_end_close.c", "./pipe_end_close"),
    ("/dev lists the partitions of a disk that a running driver gets, "
     "without a lookup (devfs probed a driver only when it started)",
     "cc -o devfs_newdisk devfs_newdisk.c", "./devfs_newdisk"),
    ("root can log in on the console: the name that ttyname(3) gives for "
     "the console has a secure entry in /etc/ttys (devfs names it ttyv0)",
     "cc -o console_secure console_secure.c", "./console_secure"),
    ("socket(2) does not fail while a different process that exits closes "
     "a socket of the same driver (the filp of the socket in close looked "
     "open, and the driver gave its ID again)",
     "cc -o sock_close_reuse sock_close_reuse.c", "./sock_close_reuse"),
    ("a new thread of a system service has its TLS base at its first "
     "instruction (PM set the TLS base after sys_exec() let the thread run)",
     "cc -static -D_MINIX_SYSTEM=1 -o svc_threadtls svc_threadtls.c -lsys "
     "-lpthread", "sh svc_threadtls.sh"),
    ("the first call of a new thread of a system service to VFS gets a "
     "reply (PM let the thread run before VFS knew it)",
     "cc -static -D_MINIX_SYSTEM=1 -o svc_vfsfirst svc_vfsfirst.c -lsys "
     "-lpthread", "sh svc_vfsfirst.sh"),
    ("the kernel reads and writes the table of asynchronous messages of a "
     "sender on a different CPU in the order of the protocol",
     "cc -static -D_MINIX_SYSTEM=1 -o svc_asyn svc_asyn.c -lsys",
     "sh svc_asyn.sh"),
    ("a SENDREC ends with its asynchronous reply",
     "cc -static -D_MINIX_SYSTEM=1 -o svc_replyflag svc_replyflag.c -lsys",
     "sh svc_replyflag.sh"),
    ("a call that changes a directory and a lookup of the directory do not "
     "wait for each other",
     "cc -o vfs_dirlock vfs_dirlock.c", "./vfs_dirlock"),
    ("accept(2) returns a connection that the client closed",
     "cc -o uds_early_close uds_early_close.c", "./uds_early_close"),
    ("a thread of a system service has the privileges of the service",
     "cc -static -D_MINIX_SYSTEM=1 -o svc_thread_srv svc_thread_srv.c "
     "-lsys -lpthread", "sh svc_thread.sh"),
    ("a new thread of a system service does not receive the messages that "
     "wait for the leader (sys_fork copied the queue of senders of the "
     "parent to the thread)",
     "cc -static -D_MINIX_SYSTEM=1 -o svc_fqueue svc_fqueue.c -lsys -lpthread",
     "sh svc_fqueue.sh"),
    ("RS restarts a crashed system service that has threads",
     "cc -static -D_MINIX_SYSTEM=1 -o svc_restart_srv svc_restart_srv.c "
     "-lsys -lpthread", "sh svc_restart.sh"),
    ("the time stamp of a notification is not before the tick of getticks",
     "true", "sh notify_time.sh"),
    ("devman adds a device and sends one reply (DEVMAN_ADD_DEV)",
     "true", "sh devman_add.sh"),
    ("devman gives the device events on /dev/devctl; devmand waits for them",
     "true", "sh devctl.sh"),
    ("the PCI functions are in the device tree, with their drivers",
     "true", "sh pci_tree.sh"),
    ("the drivers answer the pings of RS while PM is busy",
     "cc -o pm_flood pm_flood.c", "sh driver_ping.sh"),
    ("a named pipe gets a new PFS node after VFS releases its vnode",
     "cc -o fifo_reopen fifo_reopen.c",
     "mkdir -p /usr/tmp/fifo_reopen && cd /usr/tmp/fifo_reopen && "
     "/tmp/regress/fifo_reopen"),
    ("a named pipe opens for read and write (O_RDWR)",
     "cc -o fifo_rdwr fifo_rdwr.c", "./fifo_rdwr"),
    ("the PATH of a login session has the sbin directories (login.conf)",
     "cc -o login_path login_path.c -lutil", "./login_path"),
    ("execve of a directory, a FIFO or a device fails with EACCES",
     "cc -o exec_notreg exec_notreg.c", "./exec_notreg"),
    ("writable MAP_SHARED file mappings: coherence, msync and write-back",
     "cc -o mmap_shared mmap_shared.c", "sh mmap_shared.sh ."),
    ("a physical page holds more than 255 references (file cache, memory "
     "object)", "cc -o page_refs page_refs.c", "./page_refs"),
    ("pkg makes, installs, checks, upgrades and removes a package",
     "true", "sh pkg.sh"),
    ("libarchive writes and reads the formats of pkg(8), with each compression, "
     "and restores the owner of a symbolic link",
     "cc -o libarchive libarchive.c -larchive -lzstd -llzma -lbz2 -lz",
     "./libarchive"),
    ("explicit_bzero(3) writes the zeroes to memory that nobody reads again "
     "(libc did not have the function)",
     "cc -O2 -o explicit_bzero explicit_bzero.c", "./explicit_bzero"),
    ("/dev/fd/N and /dev/stdin duplicate a descriptor",
     "cc -o dev_fd dev_fd.c", "./dev_fd"),
    ("RLIMIT_NOFILE limits the file descriptors (open, dup, dup2, "
     "F_DUPFD, fork, execve)",
     "cc -o rlimit_nofile rlimit_nofile.c", "./rlimit_nofile"),
    ("fork(2) does not give the child a lock of rtld that a different thread holds",
     "cc -o fork_rtld_lock fork_rtld_lock.c -lpthread", "./fork_rtld_lock"),
    ("an unmount stops the file server at once (a thread of MFS took the SIGTERM of "
     "RS and dropped it)",
     "true", "sh umount_stop.sh"),
    ("fork(2) while a different thread waits in a page fault of a file mapping",
     "cc -o fork_pagein fork_pagein.c -lpthread", "sh fork_pagein.sh ."),
    ("after wait(2), the files of the file mappings of the child are closed: "
     "an unmount at once does not give EBUSY",
     "cc -o exit_unmap exit_unmap.c", "sh exit_unmap.sh ."),
    ("2000 files of one file system open at the same time (MFS and ext2 had 512 "
     "inodes in memory)",
     "cc -o fs_open_many fs_open_many.c", "sh fs_open_many.sh ."),
    ("exits that close files of mappings while other processes fork: each "
     "thread of PM gets the reply of VM to its own request",
     "cc -o exit_close_fork exit_close_fork.c", "./exit_close_fork 20"),
    ("sigaltstack(2) and SA_ONSTACK",
     "cc -o sigaltstack sigaltstack.c -lpthread", "./sigaltstack"),
    ("the return from a system call takes no interrupt in kernel mode",
     "cc -o kint_window kint_window.c", "./kint_window 15 /dev/minix/c0d0"),
    ("a process below processes that make many system calls gets the CPU",
     "cc -o sched_starve sched_starve.c", "./sched_starve 10"),
    ("the scheduler moves busy processes to idle CPUs",
     "cc -o sched_spread sched_spread.c", "./sched_spread"),
    ("the child of a fork has the FPU state of its parent, and the parent "
     "keeps it, when the CPU of the parent becomes idle or takes other work",
     "cc -o fork_fpu fork_fpu.c", "./fork_fpu"),
    ("a server runs with the priority of a caller of high priority",
     "cc -o prio_donate prio_donate.c", "./prio_donate"),
    ("a file system runs with the priority of a reader of high priority",
     "cc -o prio_donate prio_donate.c", "./prio_donate read"),
    ("the time of a server counts against the quantum of its caller",
     "cc -o prio_charge prio_charge.c", "./prio_charge"),
    ("PM stops and starts processes for signals while the scheduler moves "
     "them between CPUs (a move released the stop of PM)",
     "cc -o sig_move sig_move.c", "./sig_move 15"),
    ("select(2) ends with EBADF when a different thread closes the last "
     "descriptor that it watches (a free filp stayed in the select slot)",
     "cc -o select_close select_close.c -lpthread", "./select_close"),
    ("a read of a pipe ends when a different thread closes the descriptor "
     "(the read waited forever, or VFS lost the filp: assert f != NULL)",
     "cc -o pipe_close_revive pipe_close_revive.c -lpthread",
     "./pipe_close_revive"),
    ("a sleep or time-out of 1 ms ends in a few ms",
     "cc -o sleep_resolution sleep_resolution.c", "./sleep_resolution"),
    ("a process that runs less than one tick at a time gets the ticks",
     "cc -o tick_charge tick_charge.c", "./tick_charge 3"),
    ("setlocale(3) loads a UTF-8 locale in a dynamic program",
     "cc -o locale_utf8 locale_utf8.c", "./locale_utf8"),
    ("the fixed-width integer types are not macros (token pasting)",
     "cc -o stdint_names stdint_names.c", "./stdint_names"),
    ("sendmmsg and recvmmsg send and receive more than one datagram",
     "cc -o mmsg mmsg.c", "./mmsg"),
    ("close of a socket ends the calls of other threads on it with EBADF",
     "cc -o close_blocked close_blocked.c -lpthread", "./close_blocked"),
    ("ppoll waits with a time limit and a signal mask",
     "cc -o ppoll ppoll.c", "./ppoll"),
    ("poll sets POLLNVAL for a descriptor that is not open",
     "cc -o poll_nval poll_nval.c", "./poll_nval"),
    ("getpassfd and getpass_r read a password",
     "cc -o getpassfd getpassfd.c", "./getpassfd"),
    ("<endian.h>, <net/if_tun.h> and ifa_addrflags of getifaddrs",
     "cc -o netbsd_api netbsd_api.c", "./netbsd_api"),
    ("AT_SUN_EXECNAME is the path of the program, static and dynamic",
     "cc -static -o execname_s execname.c && "
     "cc -dynamic -o execname_d execname.c",
     "d=/usr/tmp/execname && mkdir -p $d && cp execname_s execname_d $d && "
     "$d/execname_s && $d/execname_d"),
    ("closefrom succeeds if no descriptor in the range is open",
     "cc -o closefrom closefrom.c", "./closefrom"),
    ("lwIP takes the buffers of a full TCP receive queue from the memory pool "
     "of LWIP, not from malloc() (the allocator options of lwIP 2.2)",
     "cc -o tcp_fill_pool tcp_fill_pool.c", "./tcp_fill_pool"),
    ("LWIP gives more than 256 TCP and UDP sockets and more than 16 raw "
     "sockets (lwIP took its objects from static pools sized for the limits)",
     "cc -o many_sockets many_sockets.c", "./many_sockets"),
    ("devfs and procfs files have a st_blksize of at least 4096, so that "
     "stdio writes to /dev/null in large parts (libvtreefs left it 0, and "
     "curl -o /dev/null made a write(2) for each 1 KB)",
     "cc -o dev_blksize dev_blksize.c", "./dev_blksize"),
    ("a new process gets a clean FPU state, the kernel turns on AVX, and "
     "processes keep their YMM registers over context switches (FNINIT left "
     "the SSE registers of the process before; CR4.OSXSAVE was off)",
     "cc -O1 -o fpu_state fpu_state.c", "./fpu_state"),
    ("threads of a static program use their own resolver state "
     "(curl: Could not resolve host)",
     "cc -static -o res_threads-static res_threads.c -lpthread",
     "./res_threads-static"),
    ("threads of a dynamic program use their own resolver state",
     "cc -o res_threads res_threads.c -lpthread", "./res_threads"),
    ("select and poll: a device without a select hook is ready",
     "cc -o select_devnull select_devnull.c", "./select_devnull"),
    ("poll on a pipe: the close of a duplicate of the write end is no EOF",
     "cc -o pipe_select_close pipe_select_close.c", "./pipe_select_close"),
    ("ssh logs in to sshd with a key, and scp copies a file",
     "true", "sh ssh_login.sh"),
    ("mlock, munlock, mlockall and munlockall are in libc",
     "cc -o mlock mlock.c", "./mlock"),
    ("a library can call pthread_create in a program without libpthread",
     "cc -o pthread_weak pthread_weak.c && "
     "cc -DTHREADED -o pthread_weak_mt pthread_weak.c -lpthread",
     "./pthread_weak && ./pthread_weak_mt"),
    ("a thread park and unpark do not use PM (the kernel parks threads)",
     "cc -o park_nopm park_nopm.c -lpthread", "./park_nopm"),
    # Last: the console stays on a frame buffer that is not on the screen.
    ("TTY draws the console on the frame buffer of a display driver "
     "(TTY_FB_SET): the console changes from the VGA text mode to 80x30 "
     "characters on 640x480 pixels, TTY notifies the driver after it "
     "draws (panel self refresh of i915), and TTY stops its use of the "
     "frame buffer after a request with the address 0",
     "true", "sh tty_fb.sh"),
    ("each thread of a system service has the I/O privilege level of the "
     "service after sys_enable_iop(): a new thread and a thread that "
     "existed before the call (sys_exec() of a thread reset the level, and "
     "the kernel gave it only to the calling thread)",
     "cc -static -D_MINIX_SYSTEM=1 -o svc_iopl svc_iopl.c -lsys -lpthread",
     "sh svc_iopl.sh"),
]

# The checks of the dtrace suite: harness/guest/dtrace.
DTRACE_CHECKS = [
    ("dtrace -l lists the ipc, profile and dtrace probes", "true",
     "sh dtrace.sh list"),
    ("an error of the DTrace framework gets to the caller",
     "cc -o dterrno dterrno.c", "./dterrno"),
    ("a D program with BEGIN and exit()", "true", "sh dtrace.sh begin"),
    ("ipc:::send fires once for each message to PM",
     "cc -o dtloop dtloop.c", "sh dtrace.sh send"),
    ("ipc:::receive gives the source endpoint",
     "cc -o dtloop dtloop.c", "sh dtrace.sh receive"),
    ("the profile provider fires", "true", "sh dtrace.sh profile"),
    ("the aggregations have the records of each CPU", "true",
     "sh dtrace.sh cpus"),
    ("the framework accepts a buffer of 80 % of its limit", "true",
     "sh dtrace.sh bufsize"),
    ("VM makes no kernel call (amd64) or one kernel call for a page fault "
     "that only adds a mapping",
     "cc -o dtfault dtfault.c", "sh dtrace.sh vmfaults"),
    ("VM clears and copies pages through its direct map, without kernel "
     "calls (amd64)", "true", "sh dtrace.sh vmclear"),
    ("VM does not stop a space that waits for VM before it changes the "
     "page table (SMP)", "true", "sh dtrace.sh vminhibit"),
    ("stack() and ustack() have the stacks of the time of the probe",
     "cc -O1 -fno-omit-frame-pointer -o dtustack dtustack.c",
     "sh dtrace.sh stacks"),
]

# The checks of UFS (docs/ufs.md) use a vnd disk, and ramdisk.sh the RAM disk.
UFS_CHECKS = [
    ("newfs, dumpfs, tunefs, growfs and fsck_ffs work on a disk (the size "
     "of the disk comes from the ioctls of libblockdriver)",
     "true", "sh tools.sh"),
    ("the UFS file server: files, holes, truncation, names, directories, "
     "attributes, mappings and programs on UFS2; fsck_ffs finds no error",
     "cc -o ufs_ops ufs_ops.c", "sh fs.sh 2"),
    ("the same operations on UFS1", "true", "sh fs.sh 1"),
    ("8 processes use one UFS file system at the same time; fsck_ffs finds "
     "no error", "cc -o ufs_stress ufs_stress.c", "sh stress.sh"),
    ("UFS on the RAM disk; \"ramdisk SIZE\" uses /dev/md0",
     "true", "sh ramdisk.sh"),
    ("the pages of a shared mapping of a removed file do not go to a new "
     "file with the same number (a sync wrote them to a directory: \"ffs_write: "
     "dir write\")", "cc -o ufs_mapreuse ufs_mapreuse.c", "sh mapreuse.sh"),
    ("dump and restore: a full and a level 1 dump, restored into a new file "
     "system, give the same tree; dump reads the mounted UFS root",
     "true", "sh dump.sh"),
    ("the UFS service lives when user processes use all memory: the "
     "buffer cache does not grow into the memory reserve of VM (its pages "
     "came on demand, and a page fault of the service failed)",
     "cc -o ufs_lowmem ufs_lowmem.c", "sh lowmem.sh"),
    ("an unmount stops the UFS file server at once (the leader dropped the "
     "SIGTERM of RS, and RS killed the server after 3 s)",
     "true", "sh umount_stop.sh"),
    ("the last unmount after a SIGTERM of the UFS service gets its reply "
     "(the leader ended before the thread of the pool sent the reply, and "
     "VFS wrote \"ignoring failed umount attempt\")",
     "true", "sh umount_sigterm.sh"),
    ("a mount for writing clears the flag of soft updates of newfs (the "
     "service has no soft updates; with the flag, fsck -p after a power cut "
     "stopped with \"UNEXPECTED SOFT UPDATE INCONSISTENCY\")", "true",
     "sh softdep.sh"),
    ("the buffer cache does not ask VM for the memory statistics for each new "
     "buffer (with 3.5 GB of memory UFS wrote 3.6 MB/s)", "true",
     "sh vm_info.sh"),
]

# A check that deadlocks must not stop the guest agent: run the program in the
# background and kill it after a time. The longest checks need approximately
# 10 s on a host without load: the limit is for a host that runs many nodes.
GUEST_CHECK_SECONDS = 60
UFS_CHECK_SECONDS = 120

# Races that a check of REGRESS_CHECKS finds only now and then: the same
# programs for minutes, and random calls of many threads. The suite runs
# only when a person or the nightly CI job (harness/ci) asks for it: it is
# not in DEFAULT_SUITES.
STRESS_CHECKS = [
    ("PM stops and starts processes for signals while the scheduler moves "
     "them between CPUs, for 4 minutes",
     "cc -o sig_move sig_move.c", "./sig_move 240"),
    ("VFS: 4 processes of 8 threads do random calls on the same file "
     "descriptors (open, close, dup2, select, poll, fork), for 4 minutes",
     "cc -o vfs_race vfs_race.c -lpthread", "./vfs_race 240 4 8"),
]
STRESS_CHECK_SECONDS = 300


def _run_guest_check(node: Node, directory: str, command: str,
                     seconds: int = GUEST_CHECK_SECONDS):
    """Run the command of a guest check in DIRECTORY, at most SECONDS long.

    At the time limit, the agent (harness/guest/tools/mxhrun.c) kills the
    command and all the processes that it started: a check that forks
    workers must not leave them to run during the next checks.
    """
    result = node.run(f"cd {directory} && {command}", timeout=seconds)
    if result.status == agent.TIMEOUT_STATUS:
        result.output += f"\nthe check did not end in {seconds} s"
    return result


def _guest_checks(cfg: Config, node: Node, log, name: str, checks,
                  seconds: int = GUEST_CHECK_SECONDS) -> int:
    """Build and run the checks of harness/guest/NAME in the guest.

    Each check can run for SECONDS. Return the number of failures.
    """
    guest_dir = f"/tmp/{name}"
    node.run_checked(f"rm -rf {guest_dir}")
    node.push([cfg.guest_dir / name], "/tmp")
    failures = 0
    for title, build_command, run_command in checks:
        result = node.run(f"cd {guest_dir} && {build_command}", timeout=300)
        if result.ok:
            result = _run_guest_check(node, guest_dir, run_command, seconds)
        failures += not result.ok
        log(f"{'PASS' if result.ok else 'FAIL'}  {title}\n{result.output}\n")
    return failures


def _hmp(node: Node, command: str) -> str:
    """Run a QEMU monitor command on the node and return its output."""
    with Qmp(node.machine.qmp_sock) as qmp:
        return qmp.execute("human-monitor-command", **{"command-line": command})


def _cpus_online(node: Node, log) -> int:
    """Check that the kernel starts each CPU of the node.

    The kernel starts the application processors with the startup IPI and
    the trampoline. A CPU that does not start is not in hw.ncpuonline.
    Return the number of failures.
    """
    ncpus = sum(1 for line in _hmp(node, "info cpus").splitlines() if "CPU #" in line)
    online = int(node.run_checked("sysctl -n hw.ncpuonline").output.split()[-1])
    ok = online == ncpus
    log(f"{'PASS' if ok else 'FAIL'}  the kernel runs on each CPU of the node "
        f"({online} of {ncpus})\n")
    return not ok


def _lapic_vectors(node: Node, log) -> int:
    """Check that no local APIC has an illegal vector (0 to 15) pending.

    The vectors 0 to 15 are illegal for interrupts. A vector that a local
    APIC accepts but cannot deliver stays in its IRR. Return the number of
    failures.
    """
    failures = 0
    ncpus = sum(1 for line in _hmp(node, "info cpus").splitlines() if "CPU #" in line)
    for cpu in range(ncpus):
        regs = {}
        for line in _hmp(node, f"info lapic {cpu}").splitlines():
            fields = line.split()
            if fields and fields[0] in ("IRR", "ISR"):
                regs[fields[0]] = [int(v.split("(")[0]) for v in fields[1:]
                                   if v[0].isdigit()]
        bad = sorted(v for vectors in regs.values() for v in vectors if v < 16)
        ok = not bad
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  CPU {cpu}: no illegal vector in the "
            f"local APIC (IRR {regs.get('IRR', [])}, ISR {regs.get('ISR', [])})\n")
    return failures


def _global_pages(node: Node, log) -> int:
    """Check that each CPU uses the global pages (CR4.PGE).

    The kernel maps its image and the direct map with the global bit. Only
    with CR4.PGE does a %cr3 load keep the TLB entries of these mappings:
    else each switch between two processes flushes them, and the kernel
    refills them. Return the number of failures.
    """
    failures = 0
    ncpus = sum(1 for line in _hmp(node, "info cpus").splitlines() if "CPU #" in line)
    with Qmp(node.machine.qmp_sock) as qmp:
        for cpu in range(ncpus):
            regs = qmp.execute("human-monitor-command",
                               **{"command-line": "info registers", "cpu-index": cpu})
            match = re.search(r"CR4=([0-9a-f]+)", regs)
            cr4 = int(match.group(1), 16) if match else 0
            ok = bool(cr4 & CR4_PGE)
            failures += not ok
            log(f"{'PASS' if ok else 'FAIL'}  CPU {cpu} uses the global pages "
                f"(CR4 {cr4:#x})\n")
    return failures


def _vm_fork_kcalls(node: Node, log) -> int:
    """Check that VM makes few kernel calls when it copies an address space.

    On SMP, VM stops a process (VMCTL_VMINHIBIT_SET) before it changes the
    page table of the process. A fork changes hundreds of entries. VM must
    stop each process once in a request, not once for each entry. The check
    compares the cycles of the kernel calls of VM with the cycles of VM in
    user mode in a loop of fork and exec: this ratio does not change much
    with the speed of the host. Return the number of failures.
    """
    result = node.run(
        "vm=$(grep -l '^[^ ]* [^ ]* [^ ]* vm ' /proc/[0-9]*/psinfo | head -1); "
        "v(){ cut -d' ' -f10,12 $vm; }; set -- $(v); u=$1; k=$2; "
        f"i=0; while [ $i -lt {FORK_LOOPS} ]; do /bin/echo >/dev/null; i=$((i+1)); done; "
        "set -- $(v); echo vmcycles $(($1 - u)) $(($2 - k))", timeout=300)
    fields = result.output.split()
    if fields[-3:-2] != ["vmcycles"]:
        log(f"FAIL  VM cycles in a fork loop: no result\n{result.output}\n")
        return 1
    user, kcall = int(fields[-2]), int(fields[-1])
    ratio = kcall / max(user, 1)
    ok = ratio <= MAX_VM_KCALL_RATIO
    log(f"{'PASS' if ok else 'FAIL'}  VM makes few kernel calls in fork and exec "
        f"(kernel calls {kcall // FORK_LOOPS} cycles, user mode {user // FORK_LOOPS} "
        f"cycles per fork, ratio {ratio:.2f}, at most {MAX_VM_KCALL_RATIO})\n")
    return not ok


def _time_page(cfg: Config, node: Node, log) -> int:
    """Check the time page: libc reads the time without a call to PM.

    harness/guest/tools/timepage.c checks that the page is valid, that its
    time agrees with the time of PM, that the monotonic time does not go
    back between processes on all CPUs, and that a call costs less than a
    tenth of a call to PM. Return the number of failures.
    """
    cpus = int(node.run_checked("sysctl -n hw.ncpu").output.split()[-1])
    tool = _guest_tool(cfg, node, "timepage")
    result = node.run(f"{tool} {max(cpus, 2)} {TIME_PAGE_READS}", timeout=300)
    fields = result.output.split()
    if fields[-6:-5] != ["timepage"]:
        log(f"FAIL  the time page: no result\n{result.output}\n")
        return 1
    flags, disagree, back, page_cycles, pm_cycles = (int(f) for f in fields[-5:])
    ok = result.status == 0
    log(f"{'PASS' if ok else 'FAIL'}  processes read the time from the time page "
        f"(flags {flags:#x}; {disagree} reads disagree with PM; {back} reads go back; "
        f"{page_cycles} cycles, PM {pm_cycles} cycles)\n")
    if not ok:
        log(result.output + "\n")
    return not ok


# The busy loops on the host CPU of QEMU while the node boots (clock suite).
LOAD_LOOPS = 4
# The host time between the two TSC readings of the clock suite.
TSC_SECONDS = 10
# The largest difference between the TSC frequency of the kernel and the
# rate of the TSC, as a fraction.
TSC_TOLERANCE = 0.01


def _tsc_rate(cfg: Config, node: Node) -> tuple[float, int]:
    """Return the rate of the TSC of the guest in cycles per second of host
    time, and the TSC frequency that the kernel uses (0 if not known)."""
    tool = _guest_tool(cfg, node, "tscfreq")
    samples = []
    for i in range(2):
        if i:
            time.sleep(TSC_SECONDS)
        before = time.monotonic()
        fields = node.run_checked(tool).output.split()
        after = time.monotonic()
        # The TSC was read at some time between 'before' and 'after'.
        samples.append(((before + after) / 2, int(fields[-2]), int(fields[-1])))
    (t0, tsc0, _), (t1, tsc1, hz) = samples
    return (tsc1 - tsc0) / (t1 - t0), hz


def _clock(cfg: Config, node: Node, log) -> int:
    """Check the TSC frequency of the kernel after a boot under host load.

    The kernel counts the time in ticks of a number of TSC cycles, from the
    TSC frequency that it measures at the boot. If the measurement counts
    timer interrupts, the interrupts that come late when the host is busy
    give a wrong frequency, and the clock of the guest is fast or slow
    until the next boot. The suite starts QEMU on one host CPU, with busy
    loops on the same CPU while the node boots. Then it compares the TSC
    frequency of the kernel with the rate of the TSC in host time. Return
    the number of failures.
    """
    host_cpu = str(max(os.sched_getaffinity(0)))
    node.machine.stop()
    loops = [subprocess.Popen(["taskset", "-c", host_cpu, sys.executable, "-c",
                               "while True: pass"]) for _ in range(LOAD_LOOPS)]
    try:
        node.start(host_cpus=host_cpu)
    finally:
        for loop in loops:
            loop.kill()
            loop.wait()
    try:
        rate, hz = _tsc_rate(cfg, node)
        error = abs(hz - rate) / rate
        ok = error <= TSC_TOLERANCE
        log(f"{'PASS' if ok else 'FAIL'}  the TSC frequency of the kernel is the rate of "
            f"the TSC after a boot under host load (kernel {hz / 1e6:.1f} MHz, TSC "
            f"{rate / 1e6:.1f} MHz, difference {error:.1%}, at most {TSC_TOLERANCE:.0%})\n")
    finally:
        node.machine.stop()
        node.start()
    return not ok


def _idle_clock(node: Node, log) -> int:
    """Check the clock of an idle node and its timer.

    The uptime of the guest comes from the TSC, with the frequency that the
    kernel measures at the boot (see _clock). The uptime must advance as the time
    of the host, also over the ticks that an idle CPU skips. When no
    process runs, the boot CPU sets its timer to the first kernel timer and
    skips the ticks between (tickless idle). Thus the vCPUs must wake less
    often than at each tick. Return the number of failures.
    """
    failures = 0
    node.run_checked("sleep 2")	# let the commands of the check end
    uptime0 = float(node.run_checked("cat /proc/uptime").output.split()[-1])
    host0 = time.monotonic()
    kvm = kvm_available()
    before = _vm_stats(node, ["halt_wakeup"]) if kvm else {}
    time.sleep(IDLE_SECONDS)
    after = _vm_stats(node, ["halt_wakeup"]) if kvm else {}
    uptime1 = float(node.run_checked("cat /proc/uptime").output.split()[-1])
    host1 = time.monotonic()

    if kvm:
        wakeups = (after["halt_wakeup"] - before["halt_wakeup"]) / IDLE_SECONDS
        ok = wakeups <= MAX_IDLE_WAKEUPS
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  an idle node does not take each tick "
            f"({wakeups:.1f} wakeups/s, at most {MAX_IDLE_WAKEUPS})\n")
    else:
        log("SKIP  wakeups of an idle node: no KVM\n")

    ratio = (uptime1 - uptime0) / (host1 - host0)
    ok = abs(ratio - 1) <= MAX_CLOCK_ERROR
    failures += not ok
    log(f"{'PASS' if ok else 'FAIL'}  the uptime of an idle node advances as the "
        f"time of the host (ratio {ratio:.4f}, error at most {MAX_CLOCK_ERROR})\n")
    return failures


def _bkl_wait(cfg: Config, node: Node, log) -> int:
    """Check system calls on all CPUs against system calls on one CPU.

    Workers call getpid(2): one worker, then one worker for each CPU. The
    kernel holds the big kernel lock while it runs, so the CPUs wait for
    each other. The kernel must not hold the lock while it does slow work
    that needs no lock: the timer, the EOI and the IPIs of the local APIC
    (each a VM exit in a virtual machine). Then a call on all CPUs costs
    little more than a call on one CPU. The log gives the cycles that the
    CPUs wait for the lock as a part of the cycles that they hold it (sysctl
    minix.bkl, harness/guest/tools/bklwait.c). Return the number of
    failures.
    """
    cpus = int(node.run_checked("sysctl -n hw.ncpu").output.split()[-1])
    if cpus < 2:
        log("SKIP  system calls on all CPUs: 1 CPU\n")
        return 0
    tool = _guest_tool(cfg, node, "bklwait")
    runs = {}
    for workers in (1, cpus):
        result = node.run(f"{tool} {workers} {BKL_CALLS}", timeout=300)
        fields = result.output.split()
        if result.status != 0 or fields[-6:-5] != ["bkl"]:
            log(f"FAIL  system calls on all CPUs: no result\n{result.output}\n")
            return 1
        runs[workers] = [int(f) for f in fields[-5:]]
    wait, kernel, contended, acquires, ms = runs[cpus]
    one_ms = max(runs[1][4], 1)
    slowdown = ms / cpus / one_ms
    ok = slowdown <= MAX_BKL_SLOWDOWN
    log(f"{'PASS' if ok else 'FAIL'}  a system call on {cpus} CPUs costs little more "
        f"than on 1 CPU ({slowdown:.1f} times, at most {MAX_BKL_SLOWDOWN}; "
        f"{cpus} workers {ms} ms, 1 worker {one_ms} ms; the CPUs wait "
        f"{wait / max(kernel, 1):.2f} of the time in the big kernel lock, "
        f"{contended} of {acquires} acquisitions wait)\n")
    return not ok


def _vm_stats(node: Node, names: list[str]) -> dict[str, int]:
    """Return KVM statistics, the sum of all CPUs of the node."""
    with Qmp(node.machine.qmp_sock) as qmp:
        vcpus = qmp.execute("query-stats", target="vcpu",
                            providers=[{"provider": "kvm", "names": names}])
    totals = dict.fromkeys(names, 0)
    for vcpu in vcpus:
        for stat in vcpu["stats"]:
            totals[stat["name"]] += stat["value"]
    return totals


# The most VM exits for each system call. A system call is a message to a
# server and a reply: the kernel returns to user mode twice. An access to a
# register of the local APIC is a VM exit; it must not occur on each return.
# With more than one CPU, the server can run on an other CPU: each message
# then wakes that CPU with an IPI and the CPU halts again. Each of these
# costs VM exits (the IPI, the EOI, the timer of the idle CPU, HLT). Thus
# the kernel moves the caller to the CPU of the server while it waits for
# the reply (IPC affinity, minix/kernel/proc.c), and the next calls stay on
# that CPU.
MAX_EXITS_PER_CALL = 0.5
MAX_EXITS_PER_CALL_SMP = 0.5
# In the xAPIC mode, KVM decodes and emulates each instruction that accesses
# a register of the local APIC (insn_emulation). In the x2APIC mode, the
# registers are MSRs, and KVM does not emulate instructions.
MAX_EMULATIONS_PER_CALL = 0.5
# The global page enable bit of CR4.
CR4_PGE = 0x80
# The loops of fork and exec for the check of the kernel calls of VM, and the
# most cycles of the kernel calls of VM, as a part of the cycles of VM in user
# mode. A kernel call for each page table entry gives about 0.9.
FORK_LOOPS = 500
MAX_VM_KCALL_RATIO = 0.5
# The check of an idle node: its time, the most wakeups of all its vCPUs in a
# second (a tick on each CPU at 60 Hz gives 60 or more), and the most error
# of its uptime, as a part of the time of the host.
IDLE_SECONDS = 20
# The waits of each kind in the check of relative time-outs (sleeptime.c).
SLEEP_REPEATS = 40
# The writes in the check of file times (filetime.c).
FILE_TIME_REPEATS = 5
# The check of system calls on all CPUs: the getpid calls of each worker,
# and the most time of a call with one worker on each CPU, as a multiple of
# the time with one worker.
BKL_CALLS = 300000
# The reads of the monotonic time of each process in the check of the time
# page.
TIME_PAGE_READS = 200000
MAX_BKL_SLOWDOWN = 4
MAX_IDLE_WAKEUPS = 40
MAX_CLOCK_ERROR = 0.01
SYSCALL_LOOPS = 200000
# The calls of each operation of the tool ipcround, and the most kernel
# entries of a call to PM or VFS (2, and a margin for the clock interrupts).
IPC_ENTRY_CALLS = 200000
MAX_IPC_ENTRIES = 2.2
# Loops of each ipcaffinity worker.
IPC_AFFINITY_LOOPS = 2000000
# The samples of the CPUs of two workers.
AFFINITY_SAMPLES = 20


def _syscall_exits(cfg: Config, node: Node, log) -> int:
    """Check the VM exits of a system call. Return the number of failures."""
    if not kvm_available():
        log("SKIP  VM exits of a system call: no KVM\n")
        return 0
    tool = _guest_tool(cfg, node, "syscalls")
    names = ["exits", "insn_emulation"]

    def stats(loops: int) -> dict[str, int]:
        before = _vm_stats(node, names)
        node.run_checked(f"{tool} {loops}", timeout=120)
        after = _vm_stats(node, names)
        return {name: after[name] - before[name] for name in names}

    # The run with no loops measures the exits of the agent and of exec.
    base, run = stats(0), stats(SYSCALL_LOOPS)
    per_call = {name: (run[name] - base[name]) / SYSCALL_LOOPS for name in names}
    cpus = int(node.run_checked("sysctl -n hw.ncpu").output.split()[-1])
    limit = MAX_EXITS_PER_CALL if cpus == 1 else MAX_EXITS_PER_CALL_SMP
    ok = per_call["exits"] <= limit
    log(f"{'PASS' if ok else 'FAIL'}  a system call causes few VM exits "
        f"({per_call['exits']:.2f} exits for each getpid with {cpus} CPUs, "
        f"at most {limit})\n")
    failures = not ok
    ok = per_call["insn_emulation"] <= MAX_EMULATIONS_PER_CALL
    log(f"{'PASS' if ok else 'FAIL'}  the local APIC uses the x2APIC mode "
        f"({per_call['insn_emulation']:.2f} emulated instructions for each getpid, "
        f"at most {MAX_EMULATIONS_PER_CALL})\n")
    return failures + (not ok)


def _ipc_entries(cfg: Config, node: Node, log) -> int:
    """Check the kernel entries of a call to PM and of a call to VFS.

    A call is a SENDREC of the caller. The server replies and receives the
    next request in one kernel call (REPLYREC). Thus a call takes two kernel
    entries. A third entry comes if the server replies and receives with two
    kernel calls. More entries come from FPU traps: the kernel switches the
    FPU state when a process uses the FPU for the first time after a process
    switch. A service that copies a message with the SSE registers causes
    such a trap on each call of a program that also uses them. Return the
    number of failures.
    """
    tool = _guest_tool(cfg, node, "ipcround")
    output = node.run_checked(f"{tool} {IPC_ENTRY_CALLS}", timeout=300).output
    failures = 0
    for name, server in (("getpid", "PM"), ("fcntl", "VFS")):
        m = re.search(rf"^{name} .* ([0-9.]+) kernel entries", output, re.M)
        entries = float(m.group(1)) if m else float("inf")
        ok = entries <= MAX_IPC_ENTRIES
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  a call to {server} takes two kernel "
            f"entries ({name}: {entries:.2f}, at most {MAX_IPC_ENTRIES})\n")
    return failures


def _cpu_affinity(cfg: Config, node: Node, log) -> int:
    """Check how the scheduler and the kernel put user processes on CPUs.

    The tool ipcaffinity runs workers that calculate with the FPU and call
    getpid(2) after each EVERY values (0: no calls).
    - The scheduler must put two workers on different CPUs.
    - The kernel moves a user process to the CPU of a server while the
      process waits for the reply, and back to its home CPU when an other
      user process uses that CPU. Thus two workers that call a server must
      also stay on different CPUs.
    - The FPU state of a worker must move with it.
    Return the number of failures.
    """
    cpus = int(node.run_checked("sysctl -n hw.ncpu").output.split()[-1])
    if cpus < 2:
        log("SKIP  user processes on CPUs: 1 CPU\n")
        return 0
    tool = _guest_tool(cfg, node, "ipcaffinity")

    # Many calls: the workers move between CPUs often.
    result = node.run(f"{tool} 2 {IPC_AFFINITY_LOOPS} 16", timeout=300)
    ok = result.status == 0 and result.output.split()[:1] == ["ok"]
    log(f"{'PASS' if ok else 'FAIL'}  the FPU state of workers that move between "
        f"CPUs stays correct\n" + ("" if ok else result.output + "\n"))
    if not ok:
        return 1

    def same_cpu(every: int) -> int:
        """Run two workers; return the samples with both on one CPU."""
        result = node.run(
            f"{tool} 2 {IPC_AFFINITY_LOOPS * 150} {every} >/dev/null & p=$!; sleep 1; "
            f"n=0; same=0; while [ $n -lt {AFFINITY_SAMPLES} ]; do "
            f"c=$(ps -axo ppid,cpuid | awk -v p=$p '$1 == p {{ print $2 }}' | sort -u | wc -l); "
            f"[ $c -eq 1 ] && same=$((same + 1)); n=$((n + 1)); done; "
            f"wait $p; echo same $same", timeout=300)
        fields = result.output.split()
        return int(fields[-1]) if fields[-2:-1] == ["same"] else AFFINITY_SAMPLES

    # The CPU of each worker comes from ps. A time measurement does not
    # show it well: a worker on its home CPU calls PM on an other CPU,
    # which costs more time, and the load of the host changes the times.
    failures = 0
    for every, title in ((0, "the scheduler puts two workers on different CPUs"),
                         (4096, "two workers that call a server stay on different CPUs")):
        same = same_cpu(every)
        ok = same <= AFFINITY_SAMPLES // 5
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  {title} (on one CPU in {same} of "
            f"{AFFINITY_SAMPLES} samples, at most {AFFINITY_SAMPLES // 5})\n")
    return failures


def _service_cpu(node: Node, log) -> int:
    """Check that a system service runs on the CPU of its configuration.

    Issue: all system services ran on the boot CPU, also lwip and the
    network drivers. On the Intel NUC, TCP into the computer kept the boot
    CPU busy (lwip 54 %, e1000 43 %) while the other CPUs were idle. The
    configuration of a service can give a CPU ("cpu 1;"), and RS sends it
    to sched, but sched_start() did not put the CPU in its message, and
    pick_cpu() of sched put each system process on the boot CPU. The check:
    e1000.conf gives CPU 1, thus on a node with two or more CPUs each e1000
    driver must run on CPU 1. Return the number of failures.
    """
    cpus = int(node.run_checked("sysctl -n hw.ncpu").output.split()[-1])
    if cpus < 2:
        log("SKIP  a system service runs on the CPU of its configuration: 1 CPU\n")
        return 0
    out = node.run_checked("ps -axo cpuid,comm | awk '$2 ~ /e1000$/ { print $1 }'").output
    found = out.split()
    ok = bool(found) and all(c == "1" for c in found)
    log(f"{'PASS' if ok else 'FAIL'}  a system service runs on the CPU of its "
        f"configuration (CPUs of e1000: {' '.join(found) or 'none'})\n")
    return not ok


def _ufs_root_power_cut(node: Node, log) -> int:
    """Check that the boot repairs the UFS file systems after a power cut.

    UFS marks a file system as not clean while it is mounted for writing, and
    the ufs service mounts a file system that is not clean only for reading.
    After a power cut, the boot RAM disk must run fsck_ffs -p on the root file
    system before the mount, and /etc/rc.minix on /usr and /home. fsck_ffs -p
    repairs only the damage that the order of the writes of UFS allows.
    Return the number of failures.
    """
    title = ("after a power cut, the boot repairs the UFS file systems of the disk and "
             "mounts them for writing")
    root = node.run("mount | awk '$3 == \"/\" { print $5 }'").output.strip()
    if root != "ufs":
        log(f"SKIP  {title}: the root file system is {root or 'unknown'}\n")
        return 0
    token = f"powercut-{secrets.token_hex(4)}"
    node.run_checked(f"echo {token} >/root/powercut && sync")
    console = node.machine.console_log
    start = console.stat().st_size if console.exists() else 0
    node.machine.stop(force=True)
    node.start()
    with open(console, "rb") as f:
        f.seek(start)
        boot = f.read().decode(errors="replace")
    log("".join(f"      boot: {line}\n" for line in boot.splitlines()
                if line.startswith(("/dev/", "** ", "Root device")) or "CLEAN" in line))
    out = node.run("cat /root/powercut; mount | awk '$5 == \"ufs\"'; "
                   "for d in / /usr /home; do echo w >$d/powercut.w && rm $d/powercut.w && "
                   "echo writable $d; done; rm -f /root/powercut").output
    log("".join(f"      {line}\n" for line in out.splitlines()))
    ok = token in out and all(f"writable {d}" in out for d in ("/", "/usr", "/home"))
    log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
    return not ok


# The power cuts of _ufs_disk_power_cut(), and its disk (an NVMe disk).
UFS_POWER_CUTS = 3
UFS_CUT_DISK = "nda0"
# A shell loop that changes the metadata of the directory $1 all the time.
UFS_CUT_WRITER = ("n=0; while :; do date >>$1/log; echo $n >$1/t.$n && mv $1/t.$n $1/t; "
                  "mkdir $1/n.$n && rmdir $1/n.$n; cp -R /etc $1/e.$((n % 4)); "
                  "rm -rf $1/e.$(((n + 2) % 4)); n=$((n + 1)); done")


def _ufs_disk_power_cut(node: Node, log) -> int:
    """Cut the power of a node while a process changes files on UFS.

    The file system comes from newfs, which turns soft updates on. The ufs
    service has none: its mount must clear their flag, or fsck_ffs -p stops at
    the damage of synchronous metadata ("UNEXPECTED SOFT UPDATE
    INCONSISTENCY"). After each start, fsck_ffs -p must repair the file
    system. A file whose size ended in a hole gets a shorter size, but keeps
    its indirect block: a second fsck_ffs -p clears it, as the boot after the
    next power cut does. fsck_ffs -n must then find no error. Return the
    number of failures.
    """
    image = node.machine.run_dir / "ufs-cut.img"
    with open(image, "wb") as f:
        f.truncate(256 << 20)
    extra = ["-drive", f"file={image},if=none,id=cut,format=raw",
             "-device", f"nvme,drive=cut,serial={UFS_CUT_DISK}"]
    disk = f"/dev/{UFS_CUT_DISK}"
    node.machine.stop()
    failures = 0
    try:
        node.start(extra=extra)
        # The copies that the writer removes at once: their blocks go to new
        # files and indirect blocks.
        node.run_checked(f"newfs {disk} >/dev/null && mkdir -p /mnt/cut && "
                         f"mount -t ufs {disk} /mnt/cut && "
                         "for i in 0 1 2 3; do cp -R /etc /mnt/cut/e.$i; done; "
                         "umount /mnt/cut", timeout=300)
        for cycle in range(1, UFS_POWER_CUTS + 1):
            node.run_checked(f"mkdir -p /mnt/cut && mount -t ufs {disk} /mnt/cut && "
                             f"(sh -c '{UFS_CUT_WRITER}' sh /mnt/cut </dev/null "
                             ">/dev/null 2>&1 &)")
            time.sleep(2 + secrets.randbelow(4000) / 1000)
            node.machine.stop(force=True)
            node.start(extra=extra)
            run = node.run(f"fsck_ffs -p {disk}; echo fsck-status $?; "
                           f"fsck_ffs -p -f {disk}; echo fsck-status $?; "
                           f"fsck_ffs -n -f {disk}", timeout=300)
            errors = re.findall(r"^[A-Z]{2,}[A-Z ]*[A-Z]\b.*$", run.output, re.M)
            ok = run.output.count("fsck-status 0") == 2 and not errors
            failures += not ok
            log(f"{'PASS' if ok else 'FAIL'}  power cut {cycle} of {UFS_POWER_CUTS} while "
                "a process changes files on a UFS file system of newfs: fsck_ffs -p "
                f"repairs it\n{run.output}\n")
    finally:
        node.machine.stop()
        node.start()
        image.unlink(missing_ok=True)
    return failures


# The partitions of the GPT of _gpt_disk(): the number, the first sector and
# the number of sectors. The entry 4 is empty, and there is a hole after 3.
GPT_PARTS = [(1, 2048, 20480), (2, 22528, 8192), (3, 30720, 4096),
             (5, 65536, 16384), (6, 81920, 8192), (7, 131072, 131072)]


def _gpt_disk(node: Node, log) -> int:
    """Check that the disk drivers read a GUID partition table.

    The host makes the table with sfdisk. The node must show each partition
    with the FreeBSD name (nda0p1, nda0p7) and its size, and no node for the
    empty entry 4. A UFS file system on partition 7 (a device of a
    sub-partition) must work, and the data of partition 6 must not change.
    Return the number of failures.
    """
    image = node.machine.run_dir / "gpt.img"
    with open(image, "wb") as f:
        f.truncate(160 << 20)
    # sfdisk gives the numbers in order: make entry 4, then remove it.
    table = "label: gpt\n" + "".join(
        f"start={first}, size={size}, type=L\n"
        for _, first, size in sorted(GPT_PARTS + [(4, 40960, 2048)]))
    subprocess.run(["sfdisk", "-q", str(image)], input=table.encode(), check=True)
    subprocess.run(["sfdisk", "-q", "--delete", str(image), "4"], check=True)
    pattern = secrets.token_bytes(8192 * 512)
    with open(image, "r+b") as f:
        f.seek(81920 * 512)
        f.write(pattern)
    extra = ["-drive", f"file={image},if=none,id=gpt,format=raw",
             "-device", "nvme,drive=gpt,serial=gpt"]
    failures = 0

    def result(title: str, ok: bool, output: str = "") -> None:
        nonlocal failures
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n{output.rstrip()}\n")

    node.machine.stop()
    try:
        node.start(extra=extra)
        run = node.run("lsblk -b -n -l -o NAME,SIZE /dev/nda0; ls /dev | grep '^nda0'")
        sizes = dict(re.findall(r"^(nda0p\d+)\s+(\d+)", run.output, re.M))
        expected = {f"nda0p{n}": str(size * 512) for n, _, size in GPT_PARTS}
        result("the drivers read a GUID partition table: lsblk shows the "
               "partitions 1 to 7 with their sizes, and not the empty entry 4",
               sizes == expected and "nda0p4" not in run.output, run.output)
        run = node.run("newfs /dev/nda0p7 >/dev/null && mkdir -p /mnt/gpt && "
                       "mount -t ufs /dev/nda0p7 /mnt/gpt && "
                       "cp -R /etc /mnt/gpt/etc && umount /mnt/gpt && "
                       "fsck_ffs -n -f /dev/nda0p7 && echo gpt-ok")
        result("UFS on partition 7 of a GPT (a device of a sub-partition)",
               "gpt-ok" in run.output, run.output)
    finally:
        node.machine.stop()
        node.start()
    with open(image, "rb") as f:
        f.seek(81920 * 512)
        same = f.read(len(pattern)) == pattern
    check = subprocess.run(["sfdisk", "--verify", str(image)], capture_output=True,
                           text=True)
    result("the data of partition 6 did not change, and the table is valid",
           same and check.returncode == 0, check.stdout + check.stderr)
    image.unlink(missing_ok=True)
    return failures


def _service_cpu_option(node: Node, log) -> int:
    """Check that the boot option svc_cpu puts system services on its CPUs.

    RS takes the CPU of a service from the boot option svc_cpu
    ("pm=1,mfs=2"), to compare the times with and without a CPU. There is no
    default CPU. Start the node again with svc_cpu=pm=1,mfs=1,pfs=1: PM, PFS
    and each MFS must run on CPU 1. Then start the node again with its boot
    options. Return the number of failures.
    """
    cpus = int(node.run_checked("sysctl -n hw.ncpu").output.split()[-1])
    if cpus < 2:
        log("SKIP  the boot option svc_cpu puts services on its CPUs: 1 CPU\n")
        return 0
    opts = node.boot_opts()
    node.machine.stop()
    node.set_boot_opts(opts + ["svc_cpu=pm=1,mfs=1,pfs=1"])
    try:
        node.start()
        out = node.run_checked(
            "ps -axo cpuid,comm | awk '{ n = $2; gsub(/^\\(|\\)$|^.*\\//, \"\", n) }"
            " n ~ /^(pm|mfs|pfs)$/ { print n \"=\" $1 }'").output
    finally:
        node.machine.stop()
        node.set_boot_opts(opts)
        node.start()
    found = out.split()
    names = {f.split("=")[0] for f in found}
    ok = names == {"pm", "mfs", "pfs"} and all(f.endswith("=1") for f in found)
    log(f"{'PASS' if ok else 'FAIL'}  the boot option svc_cpu puts services on "
        f"its CPUs (svc_cpu=pm=1,mfs=1,pfs=1: {' '.join(found) or 'none'})\n")
    return not ok


def _apic(cfg: Config, node: Node, log) -> int:
    """Check the I/O APIC entries of the PCI interrupts.

    A PCI interrupt is level triggered, and devices can share it. If the
    I/O APIC entry is edge triggered, an interrupt is lost when a device
    asserts the line while an other device holds it asserted. QEMU connects
    the PCI interrupt links to the ISA IRQs 5, 9, 10 and 11; the ACPI MADT
    makes these IRQs level triggered. Return the number of failures.
    """
    pins = {}
    for line in _hmp(node, "info pic").splitlines():
        fields = line.split()
        if len(fields) > 5 and fields[0] == "pin":
            pins[int(fields[1])] = {"vector": int(fields[4].removeprefix("vec=")),
                                    "level": "level" in fields,
                                    "masked": "masked" in fields}
    irqs = sorted({int(m) for m in re.findall(r"IRQ (\d+), pin", _hmp(node, "info pci"))})
    failures = _idle_clock(node, log)
    failures += _cpus_online(node, log)
    failures += _lapic_vectors(node, log)
    failures += _syscall_exits(cfg, node, log)
    failures += _ipc_entries(cfg, node, log)
    if build.manifest(node.snapshot()).get("arch") == "amd64":
        failures += _global_pages(node, log)
        failures += _vm_fork_kcalls(node, log)
    failures += _cpu_affinity(cfg, node, log)
    failures += _service_cpu(node, log)
    failures += _service_cpu_option(node, log)
    failures += _bkl_wait(cfg, node, log)
    failures += _time_page(cfg, node, log)
    used = [pin for pin, entry in pins.items() if entry["vector"] or not entry["masked"]]
    ok = bool(used)
    failures += not ok
    log(f"{'PASS' if ok else 'FAIL'}  the kernel uses the I/O APIC (pins {used})\n")
    for irq in irqs:
        entry = pins.get(irq)
        if entry is None or not entry["vector"]:
            log(f"SKIP  PCI IRQ {irq}: no I/O APIC entry (no driver)\n")
            continue
        ok = entry["level"]
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  PCI IRQ {irq} is level triggered "
            f"({'level' if entry['level'] else 'edge'})\n")
    failures += _watchdog_nmis(node, log)
    failures += _ipc_fast_path(cfg, node, log)
    failures += _ipc_fast_two_services(cfg, node, log)
    failures += _sig_calls_cpus(cfg, node, log)
    failures += _fork_ipi(cfg, node, log)
    failures += _idle_poll(cfg, node, log)
    failures += _vfs_notify_order(cfg, node, log)
    failures += _tick_wrap(cfg, node, log)
    failures += _prio_donate_one_cpu(cfg, node, log)
    return failures


# The CPU cycles of the busy loop of the watchdog check, in seconds of the
# boot CPU, and the least watchdog NMIs in that time. The watchdog counts
# the cycles in which the CPU does not halt, and sends one NMI for each
# second of cycles.
WATCHDOG_BUSY_SECONDS = 4
MIN_WATCHDOG_NMIS = 2


def _watchdog_nmis(node: Node, log) -> int:
    """Check the NMI watchdog of the kernel (boot option watchdog=1).

    The watchdog programs a performance counter of the boot CPU to send an
    NMI after a number of cycles, and the NMI handler checks that the
    clock still ticks. Start the node again with watchdog=1, keep all CPUs
    busy, and count the NMIs that KVM injects. The node must continue to
    run: the NMI can come at any instruction, also in the system call entry
    and in user mode. Then start the node again with its boot options.
    Return the number of failures.
    """
    opts = node.boot_opts()
    node.machine.stop()
    node.set_boot_opts(opts + ["watchdog=1"])
    try:
        node.start()
        cpus = int(node.run_checked("sysctl -n hw.ncpu").output.split()[-1])
        before = _vm_stats(node, ["nmi_injections"])["nmi_injections"]
        loop = ("i=0; while [ $i -lt %d ]; do (t=$(($(date +%%s) + %d)); "
                "while [ $(date +%%s) -lt $t ]; do :; done) & i=$((i+1)); done; wait"
                % (cpus, WATCHDOG_BUSY_SECONDS))
        result = node.run(loop, timeout=120)
        nmis = _vm_stats(node, ["nmi_injections"])["nmi_injections"] - before
        alive = result.status == 0 and node.run("true", timeout=30).status == 0
    finally:
        node.machine.stop()
        node.set_boot_opts(opts)
        node.start()
    ok = alive and nmis >= MIN_WATCHDOG_NMIS
    log(f"{'PASS' if ok else 'FAIL'}  the NMI watchdog runs ({nmis} NMIs in "
        f"{WATCHDOG_BUSY_SECONDS} s of busy CPUs, at least {MIN_WATCHDOG_NMIS}; "
        f"the node {'runs' if alive else 'does not answer'})\n")
    return not ok


# The checks of the IPC fast path: the calls of vfsbench (more than it can make
# before the capture; the check then ends the processes), the seconds after its
# start at which the capture reads the event trace, and the least part of its
# SENDREC calls and of its copies that must run in shared mode.
FAST_PATH_CALLS = 30000000
FAST_PATH_WAIT = 3
# A fast path that refuses the calls gives approximately 0. On a busy host, a
# part of the calls (approximately 20%) finds no thread that waits on its CPU.
MIN_FAST_PATH_RATIO = 0.6
COPY_CALLS = ("VIRCOPY", "SAFECOPYFROM", "SAFECOPYTO")


# The most parks of threads for each call of the check of the message order.
MAX_PARKS_PER_CALL = 0.1
# The captures of this check: one capture can miss the late thread.
PARK_ROUNDS = 3


def _capture_vfsbench(cfg: Config, node: Node, tool: str, op: str, procs: int = 1,
                      first: str = "true"):
    """Run calls of vfsbench in 'procs' processes, and capture the node while
    they run. Run the shell command 'first' at the start of the calls. Return
    the events of the trace and the processes."""
    from . import capture as capture_mod, inspect

    node.run_checked(f"({tool} {op} {procs} {FAST_PATH_CALLS} >/dev/null 2>&1 &) ; {first}; "
                     f"sleep {FAST_PATH_WAIT}", timeout=120)
    dest = capture_mod.capture(node, "check of the IPC fast path", resume=True)
    try:
        capture = inspect.Capture(cfg, dest)
        return capture.ktrace()[0], capture.processes()
    finally:
        shutil.rmtree(dest, ignore_errors=True)
        node.run("kill $(ps -ax | awk '/[v]fsbench/ { print $1 }')")


VM_THREADS = 4
VM_THREADS_SECONDS = 15  # each of the two programs
VM_PARALLEL_MB = 32     # memory that each process of vm_parallel_fault uses
VM_PARALLEL_RATIO = 2.3 # time of 4 processes against 1 process, at most
VM_PARALLEL_RUNS = 3
VM_LEADER_SECONDS = 3.0  # CPU time of the first thread of VM, at most


def _vm_threads(cfg: Config, node: Node, log) -> int:
    """Check VM with threads (boot option vm_threads, docs/vm-threads.md).

    Start the node again with vm_threads=4, and with ipc_fast=1: then the kernel
    parts of a page fault run on all CPUs too. Processes have page faults and
    end at all points of them, on all CPUs. The threads must do the work: "ps"
    gives the CPU time of the first thread of VM only, and that thread must stay
    idle. RS must refuse a live update of VM, because VM has more than one slot.
    Then start the node again with its boot options. Return the number of
    failures.

    Before this, ask for a live update of VM without threads. It fails on amd64 (see
    "Open items" in the document), and VM must then have its memory: a VM that made
    page tables for the full address space of amd64 used all the memory, and all
    processes got SIGSEGV.
    """
    opts = node.boot_opts()
    failures = 0

    def check(title: str, ok: bool, detail: str) -> None:
        nonlocal failures
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  {title} ({detail})\n")

    def free_pages() -> int:
        return int(node.run_checked("cat /proc/meminfo").output.split()[2])

    before = free_pages()
    try:
        node.run("minix-service update self -label vm", timeout=60)
        after = free_pages()
    except (HarnessError, TimeoutError):
        after = 0
    check("a live update of VM does not use all the memory", after > before / 2,
          f"{before} free pages before, {after} after")

    node.machine.stop()
    node.set_boot_opts(opts + [f"vm_threads={VM_THREADS}", "ipc_fast=1"])
    try:
        node.start()
        node.push([cfg.guest_dir / "regress"], "/usr/tmp")
        for name in ("vm_exit_fault", "fault_kill"):
            result = _run_guest_check(
                node, "/usr/tmp/regress",
                f"cc -o {name} {name}.c && ./{name} {VM_THREADS_SECONDS}",
                VM_THREADS_SECONDS + 60)
            check(f"VM with threads: {name}", result.status == 0,
                  result.output.strip()[-200:])
        # Other work on the host makes 4 processes slower than 1 process: one of
        # the runs must reach the ratio.
        for _ in range(VM_PARALLEL_RUNS):
            result = _run_guest_check(
                node, "/usr/tmp/regress",
                "cc -O2 -o vm_parallel_fault vm_parallel_fault.c && "
                f"./vm_parallel_fault {VM_PARALLEL_MB} {VM_PARALLEL_RATIO}", 120)
            if result.status == 0:
                break
        check("page faults of 4 processes run at the same time", result.status == 0,
              result.output.strip()[-300:])
        result = _run_guest_check(
            node, "/usr/tmp/regress",
            f"cc -O -o fork_parallel fork_parallel.c && ./fork_parallel "
            f"{VM_THREADS_SECONDS}", VM_THREADS_SECONDS + 120)
        check("4 processes fork at the same time: each reply of VM goes to the "
              "PM slot that asked", result.status == 0,
              result.output.strip()[-300:])
        result = _run_guest_check(
            node, "/usr/tmp/regress",
            "cc -O -o vm_fork_fault vm_fork_fault.c -lpthread && "
            f"./vm_fork_fault {VM_THREADS_SECONDS}", 120)
        check("a fork gives the child the pages of one time, while a thread "
              "writes to them", result.status == 0, result.output.strip()[-300:])
        result = _run_guest_check(
            node, "/usr/tmp/regress",
            "cc -O -o vm_stop_race vm_stop_race.c -lpthread && "
            f"./vm_stop_race {VM_THREADS_SECONDS}", 120)
        check("CPUs that stop processes on the same CPU at the same time stop "
              "all of them", result.status == 0, result.output.strip()[-300:])
        result = _run_guest_check(
            node, "/usr/tmp/regress",
            "cc -O -o vm_space_race vm_space_race.c -lpthread && "
            f"./vm_space_race {VM_THREADS_SECONDS}", 120)
        check("threads that write to the same new page at the same time lose no "
              "word", result.status == 0, result.output.strip()[-300:])
        result = _run_guest_check(
            node, "/usr/tmp/regress",
            "cc -o svc_stale_prio svc_stale_prio.c && sh svc_stale_prio.sh .", 120)
        check("the threads of VM do not keep the priority of a request",
              result.status == 0, result.output.strip()[-300:])
        result = _run_guest_check(
            node, "/usr/tmp/regress",
            "cc -O -o vm_protect_race vm_protect_race.c -lpthread && "
            f"./vm_protect_race {VM_THREADS_SECONDS}", 120)
        check("threads change the protection of their pages at the same time",
              result.status == 0, result.output.strip()[-300:])
        out = node.run_checked("ps -axo time,comm | grep '(vm)'").output.split()[0]
        minutes, seconds = out.split(":")
        used = 60 * int(minutes) + float(seconds)
        check("the threads of VM do its work", used <= VM_LEADER_SECONDS,
              f"the first thread used {used} s, at most {VM_LEADER_SECONDS} s")
        result = node.run("minix-service update self -label vm")
        check("RS refuses a live update of VM with threads", result.status == 78,
              f"status {result.status}, ENOSYS is 78")
    finally:
        node.machine.stop()
        node.set_boot_opts(opts)
        node.start()
    return failures


def _ipc_fast_path(cfg: Config, node: Node, log) -> int:
    """Check the IPC fast path, which is on without a boot option.

    1. The fast path does the SENDREC calls to VFS. VFS always has
       asynchronous requests to other processes (for example the reads of
       getty from the terminal). A fast path that refuses a SENDREC to a
       process with such requests does no call to VFS, and each call pays for
       the fast path and the slow path.
    2. Each idle worker of VFS waits for requests. VFS starts its workers
       before they can receive requests. A worker that waits for work of the
       main thread (it is parked) takes no request: then there are CPUs
       without a waiting worker, and the calls on them use the slow path.
    3. The copies between processes run in shared mode.
    4. A thread of VFS that does not run for some time does not stop the calls
       after it. If each call waits for the message before it, one late thread
       makes the others park, and then each call waits for the unpark of the
       call before it, also when the late thread runs again (msg_wait() in
       threads.c of VFS). One process for each CPU makes calls, and a process
       of the highest priority first stops the threads of one CPU. Later, the
       calls must not park.
    5. Messages and copies on several CPUs go to the correct process
       (ipc_shared.c).

    Start the node again without the boot option ipc_fast and with the trace of
    the calls for these checks, and then with its own boot options. Return the number of failures.
    """
    from . import ktrace

    opts, mask = node.boot_opts(), node.ktrace()
    tool = _guest_tool(cfg, node, "vfsbench")
    node.machine.stop()
    node.set_boot_opts([o for o in opts if not o.startswith("ipc_fast=")])
    node.set_ktrace(ktrace.CLASSES["call"])
    try:
        node.start()
        calls, procs = _capture_vfsbench(cfg, node, tool, "lseek")
        copies, _ = _capture_vfsbench(cfg, node, tool, "fstat")
        cpus = int(node.run_checked("sysctl -n hw.ncpu").output.split()[-1])
        busy = "nice -n -20 sh -c 'i=0; while [ $i -lt 300000 ]; do i=$((i+1)); done'"
        many = []
        for _ in range(PARK_ROUNDS):
            many += _capture_vfsbench(cfg, node, tool, "lseek", cpus, busy)[0]
            node.run_checked("while ps -ax | grep -q '[v]fsbench'; do sleep 1; done")
        node.push([cfg.guest_dir / "regress/ipc_shared.c"], "/tmp")
        race = node.run("cd /tmp && cc -O2 -o ipc_shared ipc_shared.c && ./ipc_shared",
                        timeout=300)
    finally:
        node.machine.stop()
        node.set_boot_opts(opts)
        node.set_ktrace(mask)
        node.start()

    failures = 0

    def report(ok: bool, text: str) -> None:
        nonlocal failures
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  {text}\n")

    def report_ratio(events: list[tuple[int, int]], text: str) -> None:
        # The trace keeps the last events of each CPU. On a CPU without
        # vfsbench, these are old events of other processes: use the CPU with
        # the most events.
        by_cpu = collections.defaultdict(list)
        for cpu, in_shared_mode in events:
            by_cpu[cpu].append(in_shared_mode)
        shared = max(by_cpu.values(), key=len, default=[])
        ok = bool(shared) and sum(shared) / len(shared) >= MIN_FAST_PATH_RATIO
        report(ok, f"{text} ({sum(shared)} of {len(shared)}, "
                   f"at least {MIN_FAST_PATH_RATIO:.0%})")

    report_ratio([(e.cpu, e.b) for e in calls if e.kind == "FAST"
                  and ktrace.IPC_CALLS.get(e.a) == "SENDREC"],
                 "the IPC fast path does the SENDREC calls to VFS")
    workers = [p for p in procs if p["name"] == "vfs"]
    parked = [p for p in workers if p["rts"] & ktrace.RTS_FLAGS["PARKED"]]
    report(len(workers) > 1 and not parked,
           f"each idle worker of VFS waits for requests ({len(parked)} of "
           f"{len(workers)} threads are parked)")
    report_ratio([(e.cpu, e.c) for e in copies if e.kind == "KCALL"
                  and ktrace.KERNEL_CALLS.get(e.a) in COPY_CALLS],
                 "copies between processes run in shared mode")
    names = [ktrace.IPC_CALLS.get(e.a) for e in many if e.kind == "IPC"]
    parks, sends = names.count("PARK"), names.count("SENDREC")
    report(sends > 0 and parks <= MAX_PARKS_PER_CALL * sends,
           f"a late thread of VFS does not make the later calls park ({parks} parks in "
           f"{sends} calls of {cpus} processes, at most {MAX_PARKS_PER_CALL:.0%})")
    report(race.ok, "messages and copies in shared mode go to the correct process")
    if not race.ok:
        log(race.output)
    return failures


# _ipc_fast_two_services: the CPUs of the node, the processes and the seconds of
# ufs_calls.c, and the time limit for the check.
TWO_SERVICES_CPUS = 8
TWO_SERVICES_PROCS = 16
TWO_SERVICES_SECONDS = 60
TWO_SERVICES_TIMEOUT = 150


def _ipc_fast_two_services(cfg: Config, node: Node, log) -> int:
    """Check the IPC fast path when two services have a receive pool.

    Before the kernel takes the big kernel lock, ipc_may_fast() looks for a
    waiting thread of the service in the list of its CPU (pool_waiting). At the
    same time, a different CPU can take a thread from this list (pool_pick()). If
    the function reads a link of the list two times, the second read can give
    NULL: the kernel then has a page fault at the address of p_pool_next in
    process slot 0. This needs a thread of a different service before the
    thread of VFS in the list. The file server of UFS has a receive pool, and
    many processes that use UFS on many CPUs give this state (ufs_calls.c).

    Start the node again with ipc_fast=1 and more CPUs for this check, and then
    with its own settings. Return 1 if the check fails.
    """
    opts, cpus = node.boot_opts(), node.cpus()
    node.machine.stop()
    node.set_boot_opts(opts + ["ipc_fast=1"])
    node.set_cpus(TWO_SERVICES_CPUS)
    try:
        node.start()
        node.push([cfg.guest_dir / "ufs"], "/tmp")
        try:
            result = node.run(f"cd /tmp/ufs && cc -O2 -o ufs_calls ufs_calls.c && sh calls.sh "
                              f"{TWO_SERVICES_PROCS} {TWO_SERVICES_SECONDS}",
                              timeout=TWO_SERVICES_TIMEOUT)
            ok, output = result.ok, result.output
        except (HarnessError, TimeoutError) as e:
            ok, output = False, f"the node does not answer: {e}\n"
    finally:
        node.machine.stop()
        node.set_boot_opts(opts)
        node.set_cpus(cpus)
        node.start()
    log(f"{'PASS' if ok else 'FAIL'}  the IPC fast path works while {TWO_SERVICES_PROCS} "
        f"processes use two services with a receive pool (VFS and UFS)\n")
    if not ok:
        log(output)
    return not ok


# The check of signals during calls on more CPUs: the CPUs of the node, and the
# runs of sig_calls (10 s each). Without the deferred call of do_ipc(), 4 CPUs
# stop PM in 1 to 8 runs.
SIG_CALLS_CPUS = 4
SIG_CALLS_RUNS = 8


def _sig_calls_cpus(cfg: Config, node: Node, log) -> int:
    """Check signals during calls to PM on 4 CPUs (regress/sig_calls.c).

    PM stops a process with sys_runctl() to give it a signal. When the
    process runs on a different CPU, the kernel asks that CPU to stop it
    (smp_schedule_stop_proc()). That CPU can do the request when the process
    enters the kernel for a call to PM. The kernel did the call all the same:
    PM had a stopped process (PROC_STOPPED, and VFS_CALL for the unpause)
    with a call, and stopped on the assert in do_sigprocmask(). The kernel
    keeps such a call until the process runs again or gets a signal frame
    (do_ipc(), do_sigsend()).

    Start the node again with 4 CPUs for this check, and then with its own
    settings. Return 1 if the check fails.
    """
    cpus = node.cpus()
    node.machine.stop()
    node.set_cpus(SIG_CALLS_CPUS)
    try:
        node.start()
        node.push([cfg.guest_dir / "regress" / "sig_calls.c"], "/tmp")
        try:
            result = node.run(
                f"cd /tmp && cc -Wall -o sig_calls sig_calls.c && i=0 && "
                f"while [ $i -lt {SIG_CALLS_RUNS} ]; do ./sig_calls || exit 1; "
                f"i=$((i+1)); done", timeout=SIG_CALLS_RUNS * 40 + 60)
            ok, output = result.ok, result.output
        except (HarnessError, TimeoutError) as e:
            ok, output = False, f"the node does not answer: {e}\n"
    finally:
        node.machine.stop()
        node.set_cpus(cpus)
        node.start()
    log(f"{'PASS' if ok else 'FAIL'}  signals during calls to PM on {SIG_CALLS_CPUS} CPUs "
        f"({SIG_CALLS_RUNS} runs of sig_calls)\n")
    if not ok:
        log(output[-2000:])
    return not ok

# The check of the IPIs of a fork: the forks of fork_fpu, the seconds after its
# start at which the capture reads the event trace, and the most requests to
# another CPU to save an FPU state, for each fork.
FORK_IPI_FORKS = 100000
FORK_IPI_WAIT = 3
MAX_FORK_IPI_RATIO = 0.2


def _fork_ipi(cfg: Config, node: Node, log) -> int:
    """Check that fork(2) does not stop another CPU to save an FPU state.

    SYS_FORK needs the FPU state of the parent in memory, and SYS_SCHEDULE gives
    the child its CPU. If the kernel sends an IPI to the CPU of the parent for
    these and waits for the answer, that CPU must wake up, because the parent
    waits for PM: approximately 20 us for a fork and 60 us for the scheduler.
    Thus a CPU saves the state of its FPU before it becomes idle.
    Start the node again with the event trace, run one process that forks all
    the time, and count the requests in a capture. Return the number of
    failures.
    """
    from . import capture as capture_mod, inspect, ktrace

    if (node.cpus() or 2) == 1:
        log("SKIP  the IPIs of a fork: 1 CPU\n")
        return 0
    mask, dest = node.ktrace(), None
    node.machine.stop()
    node.set_ktrace(ktrace.CLASSES["call"] | ktrace.CLASSES["ipi"])
    try:
        node.start()
        node.run_checked("rm -rf /tmp/forkipi && mkdir /tmp/forkipi")
        node.push([cfg.guest_dir / "regress" / "fork_fpu.c"], "/tmp/forkipi")
        node.run_checked(f"cd /tmp/forkipi && cc -o fork_fpu fork_fpu.c && "
                         f"(./fork_fpu 1 {FORK_IPI_FORKS} >/dev/null 2>&1 &) ; "
                         f"sleep {FORK_IPI_WAIT}", timeout=120)
        dest = capture_mod.capture(node, "check of the IPIs of a fork", resume=True)
        events, _ = inspect.Capture(cfg, dest).ktrace()
    finally:
        if dest is not None:
            shutil.rmtree(dest, ignore_errors=True)
        node.machine.stop()
        node.set_ktrace(mask)
        node.start()
    # Each ring has the last events of one CPU. Look only at the time that all
    # rings with a fork or a request have.
    save = ktrace.IPI_TASKS["SAVE_CTX"]
    forks = [e.tsc for e in events
             if e.kind == "KCALL" and ktrace.KERNEL_CALLS.get(e.a) == "FORK"]
    first = min(forks, default=0)
    ipis = sum(1 for e in events
               if e.kind == "IPI_SEND" and e.b & save and e.tsc >= first)
    ok = bool(forks) and ipis <= MAX_FORK_IPI_RATIO * len(forks)
    log(f"{'PASS' if ok else 'FAIL'}  fork(2) does not stop another CPU to save an "
        f"FPU state ({ipis} requests for {len(forks)} forks)\n")
    return not ok


# The check of idle polling: the calls to MIB of each worker, and the most
# halts (HLT exits) of a call with idle polling, as a part of the halts
# without idle polling.
IDLE_POLL_CALLS = 100000
MAX_IDLE_POLL_HALT_RATIO = 0.5
# The most VM exits of all vCPUs for each such call with idle polling. A
# CPU that finds work in its poll does not change its timer.
MAX_IDLE_POLL_EXITS_PER_CALL = 2.0


# _vfs_notify_order: the calls of poll(2), and the most delivery numbers of VFS
# for each call. A call is one message; other processes also use VFS.
NOTIFY_POLLS = 1500
NOTIFY_ROUNDS = 3
MAX_NUMBERS_PER_POLL = 1.5


def _vfs_notify_order(cfg: Config, node: Node, log) -> int:
    """Check that a notification has no place in the message order of VFS.

    The kernel gives each message to VFS a delivery number, and the threads of
    VFS handle the messages in this order. Only the main thread of VFS receives
    notifications. If a notification has a number (ipc_seq_add() in proc.c),
    the later messages wait for the main thread. It runs only on the boot CPU:
    busy processes of a higher priority on that CPU then stop all these
    messages, also when other CPUs are idle.

    poll_timeouts.c makes one call and gets one alarm notification for each
    poll(2). Count the delivery numbers in the same time. The calls of other
    processes also get numbers, but not in each round: use the round with the
    fewest numbers. Return 1 if the check fails.
    """
    from . import capture as capture_mod, inspect

    def number() -> int:
        dest = capture_mod.capture(node, "check of the message order", resume=True)
        try:
            return max(p["ipc_seq"] for p in inspect.Capture(cfg, dest).processes()
                       if p["name"] == "vfs")
        finally:
            shutil.rmtree(dest, ignore_errors=True)

    node.push([cfg.guest_dir / "regress/poll_timeouts.c"], "/tmp")
    node.run_checked("cd /tmp && cc -o poll_timeouts poll_timeouts.c")
    counts = [number()]
    for _ in range(NOTIFY_ROUNDS):
        node.run_checked(f"/tmp/poll_timeouts {NOTIFY_POLLS}", timeout=60)
        counts.append(number())
    ratio = min(b - a for a, b in zip(counts, counts[1:])) / NOTIFY_POLLS
    ok = ratio <= MAX_NUMBERS_PER_POLL
    log(f"{'PASS' if ok else 'FAIL'}  a notification has no place in the message "
        f"order of VFS ({ratio:.2f} delivery numbers for each poll(2) with a "
        f"time-out, at most {MAX_NUMBERS_PER_POLL})\n")
    return not ok


def _idle_poll(cfg: Config, node: Node, log) -> int:
    """Check that a call to a server on a different CPU does not halt the CPUs.

    Start the node again with the boot option no_ipc_affinity=1: the callers
    then stay on their CPUs. One worker for each CPU makes sysctl(3) calls to
    MIB. MIB has one thread, thus most calls go to a different CPU (a server
    with a receive pool, for example PM, answers on the CPU of the caller).
    Without idle polling (idle_poll_us=0), the CPU of the server halts after
    each reply and the CPU of the caller halts until the reply comes: each
    message wakes a halted CPU with an IPI. With idle polling, an idle CPU
    polls for work before it halts, and a CPU that gives work to a polling CPU
    sends no IPI. Count the halts of all vCPUs (HLT exits, KVM statistics) for
    each call. With idle polling, also count all VM exits for each call: a CPU
    that finds work in its poll must not change its timer (each access to the
    timer is a VM exit). Then start the node again with its boot options.
    Return the number of failures.
    """
    if not kvm_available():
        log("SKIP  idle polling: no KVM\n")
        return 0
    opts = node.boot_opts()
    per_call = {}
    exits_per_call = 0.0
    try:
        for name, extra in (("off", ["idle_poll_us=0"]), ("on", [])):
            node.machine.stop()
            node.set_boot_opts(opts + ["no_ipc_affinity=1"] + extra)
            node.start()
            tool = _guest_tool(cfg, node, "syscalls")
            cpus = int(node.run_checked("sysctl -n hw.ncpu").output.split()[-1])
            loop = (f"i=0; while [ $i -lt {cpus} ]; do {tool} {IDLE_POLL_CALLS} mib & "
                    "i=$((i+1)); done; wait")
            node.run_checked("sleep 1")
            before = _vm_stats(node, ["halt_exits", "exits"])
            node.run_checked(loop, timeout=300)
            after = _vm_stats(node, ["halt_exits", "exits"])
            calls = cpus * IDLE_POLL_CALLS
            per_call[name] = (after["halt_exits"] - before["halt_exits"]) / calls
            if name == "on":
                exits_per_call = (after["exits"] - before["exits"]) / calls
    finally:
        node.machine.stop()
        node.set_boot_opts(opts)
        node.start()
    ratio = per_call["on"] / per_call["off"] if per_call["off"] else float("inf")
    ok = ratio <= MAX_IDLE_POLL_HALT_RATIO
    log(f"{'PASS' if ok else 'FAIL'}  an idle CPU polls for work before it halts "
        f"({per_call['on']:.3f} halts for each call to a server on a different CPU, "
        f"{per_call['off']:.3f} without idle polling; ratio {ratio:.2f}, at most "
        f"{MAX_IDLE_POLL_HALT_RATIO})\n")
    exits_ok = exits_per_call <= MAX_IDLE_POLL_EXITS_PER_CALL
    log(f"{'PASS' if exits_ok else 'FAIL'}  a CPU that finds work in its idle "
        f"poll does not change its timer ({exits_per_call:.2f} VM exits for "
        f"each call to a server on a different CPU, at most "
        f"{MAX_IDLE_POLL_EXITS_PER_CALL})\n")
    return (not ok) + (not exits_ok)


# The seconds from the boot to the wrap of the 32-bit tick counter in the
# tick wrap check, and the longest wait for the wrap.
TICK_WRAP_SECONDS = 60
TICK_WRAP_WAIT = 120


def _tick_wrap(cfg: Config, node: Node, log) -> int:
    """Check the clocks when the 32-bit tick counter of the kernel wraps.

    Start the node again with the boot option tickbase, so that the counter
    wraps TICK_WRAP_SECONDS after the boot, and run
    harness/guest/regress/tick_wrap.c. Then start the node again with its
    boot options. Return the number of failures.
    """
    clockrate = node.run_checked("sysctl -n kern.clockrate").output
    hz = int(re.search(r"\bhz = (\d+)", clockrate).group(1))
    opts = node.boot_opts()
    node.machine.stop()
    node.set_boot_opts(opts + [f"tickbase={2**32 - TICK_WRAP_SECONDS * hz}"])
    try:
        node.start()
        node.run_checked("rm -rf /tmp/tickwrap && mkdir /tmp/tickwrap")
        node.push([cfg.guest_dir / "regress" / "tick_wrap.c"], "/tmp/tickwrap")
        result = node.run("cd /tmp/tickwrap && cc -o tick_wrap tick_wrap.c "
                          f"-lpthread && ./tick_wrap {TICK_WRAP_WAIT}",
                          timeout=TICK_WRAP_WAIT + 60)
    finally:
        node.machine.stop()
        node.set_boot_opts(opts)
        node.start()
    log(f"{'PASS' if result.ok else 'FAIL'}  the clocks are correct when "
        f"the tick counter wraps ({hz} Hz)\n")
    log("".join("      " + line + "\n" for line in result.output.splitlines()))
    return not result.ok


# The checks of the priority donation that _prio_donate_one_cpu runs:
# (description, program, arguments).
PRIO_DONATE_CHECKS = [
    ("a server runs with the priority of a caller of high priority",
     "prio_donate", ""),
    ("a file system runs with the priority of a reader of high priority",
     "prio_donate", "read"),
    ("the time of a server counts against the quantum of its caller",
     "prio_charge", ""),
]


def _prio_donate_one_cpu(cfg: Config, node: Node, log) -> int:
    """Check the priority donation on a node with one CPU.

    The scheduler puts the system processes on the boot CPU, and new user
    processes on the CPUs with the fewest user processes. With more than
    one CPU, the busy processes of harness/guest/regress/prio_donate.c and
    prio_charge.c thus are not on the CPU of the servers, and the checks
    cannot show a priority inversion. Start the node again with one CPU and
    run the checks there. Then start the node again with its CPUs. Return
    the number of failures.
    """
    cpus = node.cpus()
    smp = build.manifest(node.snapshot()).get("smp")
    if (cpus or (2 if smp else 1)) == 1:
        return 0    # the regress suite runs the check on this node
    node.machine.stop()
    node.set_cpus(1)
    try:
        node.start()
        node.run_checked("rm -rf /tmp/prio && mkdir /tmp/prio")
        programs = sorted({prog for _, prog, _ in PRIO_DONATE_CHECKS})
        node.push([cfg.guest_dir / "regress" / f"{prog}.c"
                   for prog in programs], "/tmp/prio")
        node.run_checked("cd /tmp/prio && " + " && ".join(
            f"cc -o {prog} {prog}.c" for prog in programs))
        results = [(desc, node.run(f"cd /tmp/prio && ./{prog} {args}",
                                   timeout=120))
                   for desc, prog, args in PRIO_DONATE_CHECKS]
    finally:
        node.machine.stop()
        node.set_cpus(cpus)
        node.start()
    failures = 0
    for desc, result in results:
        failures += not result.ok
        log(f"{'PASS' if result.ok else 'FAIL'}  {desc} (1 CPU)\n")
        log("".join("      " + line + "\n"
                    for line in result.output.splitlines()))
    return failures


# The sample rate of the QEMU audio output. It is the hardware rate of the
# play check (harness/guest/audio/play.c), so that QEMU does not convert the
# samples.
AUDIO_RATE = 48000


def audio_qemu_args() -> list[str]:
    """The QEMU arguments for an HD Audio controller with a duplex codec.

    The codec has a line output and a line input. The audio back end is
    'none': it takes the output and gives silence to the input, at the
    speed of the clock. (The 'wav' back end has no input, thus the codec
    does not run its input stream.) audio_capture() writes the output to a
    WAV file. The format is 16-bit stereo at AUDIO_RATE. The codec has no
    mixer (mixer=off): QEMU does not apply a volume, and the WAV file has
    the samples that the driver gives.
    """
    fmt = {"frequency": AUDIO_RATE, "channels": 2, "format": "s16"}
    dirs = ",".join(f"{d}.{k}={v}" for d in ("out", "in") for k, v in fmt.items())
    return ["-audiodev", f"none,id=snd0,{dirs}",
            "-device", "intel-hda", "-device", "hda-duplex,audiodev=snd0,mixer=off"]


def audio_capture(node: Node, wav: Path) -> None:
    """Write the output of the audio back end of the node to the WAV file wav.

    QEMU writes the size of the data when it stops.
    """
    _hmp(node, f"wavcapture {wav} snd0 {AUDIO_RATE} 16 2")


# The seed of the signal of harness/guest/audio/play.c.
AUDIO_SEED = 0x4d58
# The seed of the signal in the WAV file for audioplay(1).
AUDIOPLAY_SEED = 0x1234


def audio_signal(count: int, seed: int = AUDIO_SEED) -> list[int]:
    """The first count samples of the signal of harness/guest/audio/play.c.

    x(0) = seed; x(n + 1) = x(n) * 1103515245 + 12345 (mod 2^32); sample n
    is bits 16 to 31 of x(n + 1), as a signed number.
    """
    x, samples = seed, []
    for _ in range(count):
        x = (x * 1103515245 + 12345) & 0xffffffff
        samples.append(((x >> 16) ^ 0x8000) - 0x8000)
    return samples


def write_wav(path: Path, samples: list[int]) -> None:
    """Write 16-bit stereo samples at AUDIO_RATE to a WAV file."""
    data = struct.pack(f"<{len(samples)}h", *samples)
    path.write_bytes(b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVE"
                     + b"fmt " + struct.pack("<IHHIIHH", 16, 1, 2, AUDIO_RATE,
                                             AUDIO_RATE * 4, 4, 16)
                     + b"data" + struct.pack("<I", len(data)) + data)


def wav_samples(wav: Path) -> list[int]:
    """The 16-bit samples of the data chunk of a WAV file.

    The chunk goes to the end of the file: the size in the header can be
    incorrect if QEMU did not close the file.
    """
    data = wav.read_bytes()
    pos = data.find(b"data", 12)
    if pos < 0:
        return []
    body = data[pos + 8:]
    body = body[:len(body) & ~1]
    return list(struct.unpack(f"<{len(body) // 2}h", body))


def longest_run(samples: list[int], value: int) -> int:
    """Return the length of the longest run of value in samples."""
    best = run = 0
    for sample in samples:
        run = run + 1 if sample == value else 0
        best = max(best, run)
    return best


def audio_played(samples: list[int], expected: list[int]) -> bool:
    """Return True if samples has the samples of expected, one after the other."""
    head = expected[:16]
    for i in range(len(samples) - len(head) + 1):
        if samples[i:i + len(head)] == head:
            return samples[i:i + len(expected)] == expected
    return False


def _cmake(cfg: Config, node: Node, log) -> int:
    """Cross-build the CMake project harness/guest/cmake and run its programs.

    The build container runs CMake with the toolchain file
    minix/cmake/minix-amd64.cmake and the object directory of the build of
    the node, which has the cross tools and the sysroot. Return the number
    of failures.
    """
    manifest = build.manifest(node.snapshot())
    if manifest.get("arch", "i386") != "amd64":
        log("FAIL  the cmake suite needs an amd64 node\n")
        return 1
    obj = build.obj_dir(cfg, "amd64", bool(manifest.get("smp")))
    out = cfg.state / "cmake-build"
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    toolchain = cfg.repo / "minix" / "cmake" / "minix-amd64.cmake"
    command = (f"cmake -G Ninja -S {cfg.guest_dir / 'cmake'} -B {out} "
               f"-DCMAKE_TOOLCHAIN_FILE={toolchain} -DMINIX_OBJDIR={obj} && "
               f"ninja -C {out}")
    try:
        build.run_in_container(cfg, ["sh", "-c", command], {}, log=out / "build.log")
        built = True
    except HarnessError:
        built = False
    log(f"{'PASS' if built else 'FAIL'}  CMake cross-builds a C and C++ project "
        "for MINIX\n")
    if not built:
        log((out / "build.log").read_text(errors="replace")[-4000:])
        return 1
    programs = out / "programs"
    programs.mkdir()
    for name in ("hello", "threads", "libsquare.so.1"):
        shutil.copy(out / name, programs / name)
    node.run_checked("rm -rf /tmp/programs")
    node.push([programs], "/tmp")
    failures = 0
    for title, command, expected in [
            ("a static C program runs", "./hello", "hello from a static program"),
            ("a C++ program with threads, a shared library ($ORIGIN) and zlib runs",
             "./threads", "squares 4 9 16 25"),
    ]:
        result = node.run(f"cd /tmp/programs && {command}", timeout=60)
        ok = result.ok and expected in result.output
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n{result.output.rstrip()}\n")
    return failures


# QEMU user networking: the address of the guest and the address at which
# the guest finds the host.
GUEST_WAN_ADDR = "10.0.2.15"
HOST_FROM_GUEST = "10.0.2.2"


class _QuietHTTPHandler(http.server.SimpleHTTPRequestHandler):
    """An HTTP request handler that does not write a line for each request."""

    def log_message(self, *args) -> None:
        pass


def _guest_wan(node: Node) -> None:
    """Make sure that the first network card (em0) of the guest has an
    address and that the guest has a default route.

    The card uses QEMU user networking. At boot, OpenRC starts dhcpcd,
    which gets the address and the default route from QEMU. The node can
    be ready before dhcpcd has a lease: thus wait for the default route
    for a maximum of 30 seconds. If there is no default route then, set
    the address and the default route of QEMU user networking.
    """
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        if node.run("route -n get default >/dev/null 2>&1").ok:
            return
        time.sleep(1)
    node.run_checked(f"ifconfig em0 inet {GUEST_WAN_ADDR} netmask 255.255.255.0 up && "
                     f"route add default {HOST_FROM_GUEST}")


def _curl(cfg: Config, node: Node, log) -> int:
    """Check curl: HTTP to a server on the host, and HTTPS in the guest.

    A Python HTTP server on the host (127.0.0.1) gives a file of random
    data. The guest finds the host at 10.0.2.2 (QEMU user networking).
    curl -O must get the same data, and curl -f must fail with status 22
    for a file that is not there. Then harness/guest/curl/tls.sh checks
    HTTPS and the verification of certificates. Return the number of
    failures.
    """
    failures = 0
    data = secrets.token_bytes(256 * 1024)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "www"
        root.mkdir()
        (root / "data.bin").write_bytes(data)
        handler = functools.partial(_QuietHTTPHandler, directory=str(root))
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            _guest_wan(node)
            url = f"http://{HOST_FROM_GUEST}:{server.server_address[1]}"
            node.run_checked("rm -rf /tmp/curl-http && mkdir /tmp/curl-http")
            result = node.run(f"cd /tmp/curl-http && curl -sSO --max-time 60 {url}/data.bin",
                              timeout=120)
            ok = result.ok
            if ok:
                node.pull(["/tmp/curl-http/data.bin"], Path(tmp) / "pulled")
                ok = (Path(tmp) / "pulled" / "data.bin").read_bytes() == data
            failures += not ok
            log(f"{'PASS' if ok else 'FAIL'}  curl -O gets a file from an HTTP "
                f"server on the host\n{result.output}\n")
            result = node.run(f"curl -sSf -o /dev/null --max-time 60 {url}/missing; "
                              "echo status $?", timeout=120)
            ok = "status 22" in result.output
            failures += not ok
            log(f"{'PASS' if ok else 'FAIL'}  curl -f fails with status 22 for a "
                f"file that is not on the server\n{result.output}\n")
        finally:
            server.shutdown()
            server.server_close()

    node.run_checked("rm -rf /tmp/curl")
    node.push([cfg.guest_dir / "curl"], "/tmp")
    result = node.run("sh /tmp/curl/tls.sh", timeout=300)
    failures += not result.ok
    log(f"{'PASS' if result.ok else 'FAIL'}  curl verifies the certificates of "
        f"HTTPS servers\n{result.output}\n")
    return failures


# The private network of the nodes: a QEMU socket network on this multicast
# group (node.py). Each datagram on the group is one Ethernet frame.
LAN_GROUP = "230.77.88.1"
# An EtherType for local experiments (IEEE 802): no protocol of the guest
# uses the frames.
NET_ETHERTYPE = 0x88B5
NET_BURST = 5000
NET_RING = 2048  # E1000_RXDESC_NR


def _lan_frames(port: int, mac: bytes, count: int, gap: float = 0.0) -> None:
    """Send count Ethernet frames to the card with the address mac."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 0)
        src = bytes.fromhex("525400aaaaaa")
        for i in range(count):
            frame = mac + src + struct.pack(">HI", NET_ETHERTYPE, i) + bytes(50)
            sock.sendto(frame, (LAN_GROUP, port))
            if gap:
                time.sleep(gap)
    finally:
        sock.close()


# Addresses for the TCP check on the private network.
NET_HOST_MAC = bytes.fromhex("525400aaaaab")
NET_HOST_IP = "10.89.0.1"
NET_NODE_IP = "10.89.0.2"
NET_TCP_PORT = 7777
# The receive window that the guest must offer: a 16 KB window limits a
# transfer to 16 KB per round trip (about 40 MB/s on a gigabit LAN).
NET_MIN_WINDOW = 65535
# The window scale that the guest must offer: the scaled window must be able
# to hold 2 MB. A 256 KB window limits a download from a server 46 ms away
# to about 5.6 MB/s.
NET_MIN_SCALED_WINDOW = 2 * 1024 * 1024


def _inet_sum(data: bytes) -> int:
    """Return the Internet checksum of data."""
    if len(data) % 2:
        data += b"\0"
    total = sum(struct.unpack(f"!{len(data) // 2}H", data))
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return ~total & 0xFFFF


def _lan_tcp_synack(port: int, node_mac: bytes) -> tuple[int, int | None] | None:
    """Send a TCP SYN from the host to the node on the private network.

    The host answers the ARP request of the node for NET_HOST_IP. Return the
    window and the window scale shift (None if there is no window scale
    option) of the SYN-ACK of the node, or None if no SYN-ACK came.
    """
    rx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    tx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        rx.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        if hasattr(socket, "SO_REUSEPORT"):
            rx.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
        rx.bind((LAN_GROUP, port))
        rx.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                      socket.inet_aton(LAN_GROUP) + socket.inet_aton("0.0.0.0"))
        tx.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
        tx.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 0)
        host_ip = socket.inet_aton(NET_HOST_IP)
        node_ip = socket.inet_aton(NET_NODE_IP)

        # SYN with the options MSS 1460 and window scale 7.
        sport = 40000 + secrets.randbelow(20000)
        opts = struct.pack("!BBHBBBB", 2, 4, 1460, 1, 3, 3, 7)
        tcp = struct.pack("!HHIIBBHHH", sport, NET_TCP_PORT, 1, 0,
                          (20 + len(opts)) // 4 << 4, 0x02, 65535, 0, 0) + opts
        pseudo = host_ip + node_ip + struct.pack("!BBH", 0, 6, len(tcp))
        tcp = tcp[:16] + struct.pack("!H", _inet_sum(pseudo + tcp)) + tcp[18:]
        ip = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(tcp), 1, 0, 64, 6, 0,
                         host_ip, node_ip)
        ip = ip[:10] + struct.pack("!H", _inet_sum(ip)) + ip[12:]
        syn = node_mac + NET_HOST_MAC + b"\x08\x00" + ip + tcp
        tx.sendto(syn, (LAN_GROUP, port))

        deadline = time.monotonic() + 5
        rx.settimeout(0.5)
        while time.monotonic() < deadline:
            try:
                frame = rx.recv(2048)
            except socket.timeout:
                tx.sendto(syn, (LAN_GROUP, port))
                continue
            if frame[6:12] != node_mac:
                continue
            etype = struct.unpack("!H", frame[12:14])[0]
            if etype == 0x0806 and frame[20:22] == b"\x00\x01" and frame[38:42] == host_ip:
                # An ARP request for the host: answer it.
                reply = (node_mac + NET_HOST_MAC + b"\x08\x06" + frame[14:20] +
                         b"\x00\x02" + NET_HOST_MAC + host_ip + node_mac + node_ip)
                tx.sendto(reply, (LAN_GROUP, port))
                tx.sendto(syn, (LAN_GROUP, port))
                continue
            if etype != 0x0800 or frame[23] != 6:
                continue
            ihl = (frame[14] & 0x0F) * 4
            seg = frame[14 + ihl:]
            dport = struct.unpack("!H", seg[2:4])[0]
            flags, window = seg[13], struct.unpack("!H", seg[14:16])[0]
            if dport != sport or flags & 0x12 != 0x12:
                continue
            shift, opts, i = None, seg[20:(seg[12] >> 4) * 4], 0
            while i < len(opts) and opts[i] != 0:
                if opts[i] == 1:
                    i += 1
                    continue
                if opts[i] == 3:
                    shift = opts[i + 2]
                i += max(opts[i + 1], 2)
            # Reset the connection of the node.
            ack = struct.unpack("!I", seg[4:8])[0]
            rst = struct.pack("!HHIIBBHHH", sport, NET_TCP_PORT, 2, ack + 1, 5 << 4,
                              0x04, 0, 0, 0)
            rst = rst[:16] + struct.pack("!H", _inet_sum(
                host_ip + node_ip + struct.pack("!BBH", 0, 6, 20) + rst)) + rst[18:]
            rip = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 40, 2, 0, 64, 6, 0,
                              host_ip, node_ip)
            rip = rip[:10] + struct.pack("!H", _inet_sum(rip)) + rip[12:]
            tx.sendto(node_mac + NET_HOST_MAC + b"\x08\x00" + rip + rst,
                      (LAN_GROUP, port))
            return window, shift
        return None
    finally:
        rx.close()
        tx.close()


# The port of the TCP check from the node to the host, the least TCP data in
# flight that the node must keep (TCP_SND_BUF of lwIP limits it), and the
# number of segments that the host acknowledges before it stops.
NET_TCP_SINK_PORT = 7778
NET_MIN_INFLIGHT = 192 * 1024
NET_ACKED_SEGMENTS = 400

# The out of order data of the SACK check: the bytes that are missing in
# front of it, and its length.
NET_SACK_GAP = 1000
NET_SACK_LEN = 100

# The least average number of results in one reply message from the driver
# during a burst (docs/net-batching.md).
NET_MIN_BATCH = 1.5


def _tcp_segment(src_ip: bytes, dst_ip: bytes, sport: int, dport: int, seq: int,
                 ack: int, flags: int, window: int, opts: bytes = b"") -> bytes:
    """Return an IPv4 packet with a TCP segment without data."""
    tcp = struct.pack("!HHIIBBHHH", sport, dport, seq & 0xFFFFFFFF, ack & 0xFFFFFFFF,
                      (20 + len(opts)) // 4 << 4, flags, window, 0, 0) + opts
    pseudo = src_ip + dst_ip + struct.pack("!BBH", 0, 6, len(tcp))
    tcp = tcp[:16] + struct.pack("!H", _inet_sum(pseudo + tcp)) + tcp[18:]
    ip = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(tcp), 1, 0, 64, 6, 0,
                     src_ip, dst_ip)
    return ip[:10] + struct.pack("!H", _inet_sum(ip)) + ip[12:] + tcp


def _lan_tcp_sack(port: int, node_mac: bytes) -> tuple[bool, tuple[int, int] | None] | None:
    """Check the selective acknowledgments of the node on the private network.

    Connect from the host to NET_HOST_IP:NET_TCP_PORT on the node with a SYN
    that has the SACK-permitted option, and complete the handshake. Then send
    NET_SACK_LEN bytes of data NET_SACK_GAP bytes after the next expected
    byte (out of order). Return whether the SYN-ACK has the SACK-permitted
    option, and the first SACK block of the acknowledgment of the node,
    relative to the first data byte (None if there is no SACK option). Return
    None if no SYN-ACK came.
    """
    rx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    tx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        rx.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        if hasattr(socket, "SO_REUSEPORT"):
            rx.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
        rx.bind((LAN_GROUP, port))
        rx.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                      socket.inet_aton(LAN_GROUP) + socket.inet_aton("0.0.0.0"))
        tx.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
        tx.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 0)
        host_ip = socket.inet_aton(NET_HOST_IP)
        node_ip = socket.inet_aton(NET_NODE_IP)
        sport = 40000 + secrets.randbelow(20000)
        iss = 5000

        def send(packet: bytes) -> None:
            tx.sendto(node_mac + NET_HOST_MAC + b"\x08\x00" + packet, (LAN_GROUP, port))

        def segment(flags: int, seq: int, ack: int, opts: bytes = b"",
                    data: bytes = b"") -> bytes:
            packet = _tcp_segment(host_ip, node_ip, sport, NET_TCP_PORT, seq, ack, flags,
                                  65535, opts)
            if not data:
                return packet
            # Add the data and compute the checksums again.
            ihl = (packet[0] & 0x0F) * 4
            tcp = bytearray(packet[ihl:] + data)
            tcp[16:18] = b"\0\0"
            pseudo = host_ip + node_ip + struct.pack("!BBH", 0, 6, len(tcp))
            tcp[16:18] = struct.pack("!H", _inet_sum(pseudo + bytes(tcp)))
            ip = bytearray(packet[:ihl])
            ip[2:4] = struct.pack("!H", ihl + len(tcp))
            ip[10:12] = b"\0\0"
            ip[10:12] = struct.pack("!H", _inet_sum(bytes(ip)))
            return bytes(ip) + bytes(tcp)

        def options(seg: bytes) -> list[tuple[int, bytes]]:
            found, opts, i = [], seg[20:(seg[12] >> 4) * 4], 0
            while i < len(opts) and opts[i] != 0:
                if opts[i] == 1:
                    i += 1
                    continue
                size = max(opts[i + 1], 2)
                found.append((opts[i], opts[i + 2:i + size]))
                i += size
            return found

        # SYN with the options MSS 1460 and SACK permitted.
        syn = segment(0x02, iss, 0, struct.pack("!BBHBB", 2, 4, 1460, 4, 2) + b"\x01\x01")
        send(syn)
        state, node_seq, sack_ok, block = "syn", None, False, None
        deadline = time.monotonic() + 5
        rx.settimeout(0.5)
        while time.monotonic() < deadline:
            try:
                frame = rx.recv(2048)
            except socket.timeout:
                if state == "syn":
                    send(syn)
                continue
            if frame[6:12] != node_mac:
                continue
            etype = struct.unpack("!H", frame[12:14])[0]
            if etype == 0x0806 and frame[20:22] == b"\x00\x01" and frame[38:42] == host_ip:
                tx.sendto(node_mac + NET_HOST_MAC + b"\x08\x06" + frame[14:20] +
                          b"\x00\x02" + NET_HOST_MAC + host_ip + node_mac + node_ip,
                          (LAN_GROUP, port))
                continue
            if etype != 0x0800 or frame[23] != 6:
                continue
            ihl = (frame[14] & 0x0F) * 4
            seg = frame[14 + ihl:14 + struct.unpack("!H", frame[16:18])[0]]
            if struct.unpack("!H", seg[2:4])[0] != sport:
                continue
            flags = seg[13]
            if state == "syn" and flags & 0x12 == 0x12:
                node_seq = (struct.unpack("!I", seg[4:8])[0] + 1) & 0xFFFFFFFF
                sack_ok = any(kind == 4 for kind, _ in options(seg))
                send(segment(0x10, iss + 1, node_seq))
                send(segment(0x18, iss + 1 + NET_SACK_GAP, node_seq,
                             data=bytes(NET_SACK_LEN)))
                state = "data"
                continue
            if state == "data" and flags & 0x10:
                for kind, value in options(seg):
                    if kind == 5 and len(value) >= 8:
                        left, right = struct.unpack("!II", value[:8])
                        block = ((left - iss - 1) & 0xFFFFFFFF, (right - iss - 1) & 0xFFFFFFFF)
                        break
                if block is not None:
                    break
        if node_seq is None:
            return None
        send(segment(0x04, iss + 1, 0))
        return sack_ok, block
    finally:
        rx.close()
        tx.close()


def _lan_tcp_inflight(port: int, node_mac: bytes, start) -> int | None:
    """Accept a TCP connection from the node, and return its data in flight.

    start() makes the node connect to NET_HOST_IP:NET_TCP_SINK_PORT and send
    data. The host offers a large window, acknowledges the first
    NET_ACKED_SEGMENTS segments (thus the congestion window of the node
    becomes large), and then acknowledges no more data. The node then sends
    until its send queue is full of data that is not acknowledged. Return
    the largest amount of data in flight, or None if no connection came.
    """
    rx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    tx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        rx.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        if hasattr(socket, "SO_REUSEPORT"):
            rx.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
        rx.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20)
        rx.bind((LAN_GROUP, port))
        rx.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                      socket.inet_aton(LAN_GROUP) + socket.inet_aton("0.0.0.0"))
        tx.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
        tx.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 0)
        host_ip = socket.inet_aton(NET_HOST_IP)
        node_ip = socket.inet_aton(NET_NODE_IP)

        def send(packet: bytes) -> None:
            tx.sendto(node_mac + NET_HOST_MAC + b"\x08\x00" + packet, (LAN_GROUP, port))

        start()
        iss, nport, base, acked, segments, top = 1000, None, None, None, 0, None
        deadline = time.monotonic() + 20
        quiet = None
        rx.settimeout(0.2)
        while time.monotonic() < deadline:
            if quiet is not None and time.monotonic() > quiet:
                break
            try:
                frame = rx.recv(2048)
            except socket.timeout:
                continue
            if frame[6:12] != node_mac:
                continue
            etype = struct.unpack("!H", frame[12:14])[0]
            if etype == 0x0806 and frame[20:22] == b"\x00\x01" and frame[38:42] == host_ip:
                tx.sendto(node_mac + NET_HOST_MAC + b"\x08\x06" + frame[14:20] +
                          b"\x00\x02" + NET_HOST_MAC + host_ip + node_mac + node_ip,
                          (LAN_GROUP, port))
                continue
            if etype != 0x0800 or frame[23] != 6:
                continue
            ihl = (frame[14] & 0x0F) * 4
            seg = frame[14 + ihl:14 + struct.unpack("!H", frame[16:18])[0]]
            sport, dport, seq = struct.unpack("!HHI", seg[:8])
            flags = seg[13]
            if dport != NET_TCP_SINK_PORT:
                continue
            if flags & 0x02:
                # SYN: answer with a window of 64 KB << 7 and window scaling.
                nport, base = sport, (seq + 1) & 0xFFFFFFFF
                acked = base
                opts = struct.pack("!BBHBBBB", 2, 4, 1460, 1, 3, 3, 7)
                send(_tcp_segment(host_ip, node_ip, NET_TCP_SINK_PORT, sport, iss,
                                  base, 0x12, 65535, opts))
                continue
            if sport != nport or base is None:
                continue
            length = len(seg) - (seg[12] >> 4) * 4
            if length <= 0:
                continue
            end = (seq + length - base) & 0xFFFFFFFF
            top = end if top is None else max(top, end)
            if segments < NET_ACKED_SEGMENTS and seq == acked:
                acked = (seq + length) & 0xFFFFFFFF
                segments += 1
                send(_tcp_segment(host_ip, node_ip, NET_TCP_SINK_PORT, sport, iss + 1,
                                  acked, 0x10, 65535))
                if segments == NET_ACKED_SEGMENTS:
                    quiet = time.monotonic() + 3
        if top is None or acked is None:
            return None
        # Reset the connection of the node.
        send(_tcp_segment(host_ip, node_ip, NET_TCP_SINK_PORT, nport, iss + 1, 0,
                          0x04, 0))
        return top - ((acked - base) & 0xFFFFFFFF)
    finally:
        rx.close()
        tx.close()

# Sender addresses of the ARP requests of the echo check.
NET_ECHO_IP = "10.89.0.77"
NET_OTHER_IP = "10.89.0.78"


def _lan_arp_request(port: int, src_mac: bytes, sender_ip: str) -> None:
    """Broadcast an ARP request for NET_NODE_IP from src_mac and sender_ip."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 0)
        arp = (struct.pack("!HHBBH", 1, 0x0800, 6, 4, 1) + src_mac +
               socket.inet_aton(sender_ip) + bytes(6) + socket.inet_aton(NET_NODE_IP))
        sock.sendto(b"\xff" * 6 + src_mac + b"\x08\x06" + arp + bytes(18),
                    (LAN_GROUP, port))
    finally:
        sock.close()


def _net(cfg: Config, node: Node, log) -> int:
    """Check the e1000 driver with bursts of Ethernet frames from the host.

    The host sends frames to the second network card of the node (em1,
    the private network). Issue: e1000_recv() took RDH == RDT as an empty
    receive queue, but the controller makes RDH equal to RDT also when it
    has filled all the descriptors that it owns. A burst that filled the
    queue before the driver ran stopped the reception for ever (the Intel
    NUC lost its network after some minutes of use). The check: after a
    burst of NET_BURST frames, the driver must get more than one queue of
    frames, and then frames sent one at a time must all arrive.

    em1 is an 82574L, which has message signaled interrupts (MSI). Issue:
    the kernel had no MSI, and the driver used the INTx line of the card.
    The INTx line of the I219 of the Intel NUC stays quiet, thus the driver
    got its interrupts only from other devices on the same IRQ. The check:
    the driver of em1 uses MSI (and disables the INTx line of the card), and
    all the frame checks pass with only the MSI.

    Issue: the TCP receive window of lwIP was 16 KB, with no window scaling,
    and its send queue was 16 KB. A transfer can have only one window of data
    in flight, so TCP was limited to 16 KB per round trip: 22 MB/s to the
    Intel NUC and 10 MB/s from it, with an idle CPU. The check: the SYN-ACK
    of the node offers a window of at least NET_MIN_WINDOW and a window scale
    option.

    Issue: the send queue of a lwIP TCP PCB (TCP_SND_BUF) was 64 KB, and the
    data that the peer did not acknowledge stays in it. TCP from the Intel
    NUC was thus limited to 64 KB per round trip of 1.4 ms: 39-42 MB/s. The
    check: the host acknowledges the first segments of a transfer from the
    node and then no more; the node must then have at least
    NET_MIN_INFLIGHT bytes in flight.

    Issue: the QEMU socket network sends each broadcast and multicast frame
    of a node back to that node. lwIP took these echoes as frames of a
    different host: IPv6 duplicate address detection failed on em1, and ARP
    added entries with the address of the card itself. The check: the host broadcasts an ARP request for the node
    with the address of the card as source address; the node must not add
    an ARP entry for the sender. The same request from a different address
    must add an entry.

    Issue: each packet between the driver and lwIP cost one request message
    and one reply message (docs/net-batching.md). The kernel and the e1000
    driver used most of the CPU time, and the rate stopped at 25 MB/s also
    with four TCP streams. The check: during the burst of frames to the
    node, and during the TCP burst from the node, one reply message from
    the driver must hold the results of more than one packet on average
    (the minix.lwip.drivers.*_replies and *_results counters).

    Issue: lwIP 2.0 had no selective acknowledgments (SACK). When one
    packet of a large window was lost, the peer sent again all data after
    it. The check: the SYN-ACK of the node has the SACK-permitted option,
    and the node acknowledges out of order data with a SACK block for it.
    Return the number of failures.
    """
    index = node.machine.runtime().get("index")
    port = node.machine.runtime().get("lan_port")
    if index is None or port is None:
        log("FAIL  the node has no private network\n")
        return 1
    mac = bytes.fromhex(f"5254004d4c{index:02x}")

    def ipkts() -> int:
        out = node.run_checked("netstat -in -I em1 | sed -n 2p").output.split()
        return int(out[4])

    def settle() -> int:
        """Return the counter when it stops changing (5 s at most)."""
        count = ipkts()
        for _ in range(10):
            time.sleep(0.5)
            now = ipkts()
            if now == count:
                break
            count = now
        return count

    failures = 0
    msi = node.run("grep -c 'em1: interrupts by MSI' /var/log/messages").output.strip()
    ok = msi.isdigit() and int(msi) > 0
    failures += not ok
    log(f"{'PASS' if ok else 'FAIL'}  em1 uses MSI\n")

    node.run_checked("ifconfig em1 up")
    before = settle()
    _lan_frames(port, mac, 10, gap=0.01)
    single = settle() - before
    ok = single >= 10
    failures += not ok
    log(f"{'PASS' if ok else 'FAIL'}  em1 receives 10 frames from the host ({single})\n")

    def batches(kind: str) -> tuple[int, int] | None:
        """Return the counts of reply messages and results of kind."""
        out = node.run(f"sysctl -n minix.lwip.drivers.{kind}_replies "
                       f"minix.lwip.drivers.{kind}_results").output.split()
        return (int(out[0]), int(out[1])) if len(out) == 2 and all(
            x.isdigit() for x in out) else None

    def batch_check(kind: str, what: str, first, last) -> int:
        ok = first is not None and last is not None
        detail = "no counters"
        if ok:
            replies, results = last[0] - first[0], last[1] - first[1]
            ok = replies > 0 and results >= NET_MIN_BATCH * replies
            detail = f"{results} results in {replies} replies"
        log(f"{'PASS' if ok else 'FAIL'}  em1 {kind} replies hold at least "
            f"{NET_MIN_BATCH} results on average during {what} ({detail})\n")
        return not ok

    before = settle()
    recv_first = batches("recv")
    _lan_frames(port, mac, NET_BURST)
    burst = settle() - before
    failures += batch_check("recv", f"a burst of {NET_BURST} frames", recv_first,
                            batches("recv"))
    ok = burst > NET_RING
    failures += not ok
    log(f"{'PASS' if ok else 'FAIL'}  em1 receives more than {NET_RING} frames of a "
        f"burst of {NET_BURST} ({burst})\n")

    before = settle()
    _lan_frames(port, mac, 10, gap=0.01)
    after = settle() - before
    ok = after >= 10
    failures += not ok
    log(f"{'PASS' if ok else 'FAIL'}  em1 receives 10 frames after the burst ({after})\n")

    tcpbench = _guest_tool(cfg, node, "tcpbench")
    node.run_checked(f"ifconfig em1 inet {NET_NODE_IP} netmask 255.255.255.0")
    node.run_checked(f"{tcpbench} -s {NET_TCP_PORT} >/dev/null 2>&1 </dev/null &")
    time.sleep(1)
    synack = _lan_tcp_synack(port, mac)
    node.run(f"{tcpbench} -c 127.0.0.1 {NET_TCP_PORT} 0 >/dev/null 2>&1")
    if synack is None:
        ok, detail = False, "no SYN-ACK"
    else:
        window, shift = synack
        ok = (window >= NET_MIN_WINDOW and shift is not None
              and (0xFFFF << shift) >= NET_MIN_SCALED_WINDOW)
        detail = f"window {window}, window scale {shift}"
    failures += not ok
    log(f"{'PASS' if ok else 'FAIL'}  em1 TCP offers a window of at least {NET_MIN_WINDOW} "
        f"bytes with a window scale for {NET_MIN_SCALED_WINDOW} bytes ({detail})\n")

    node.run_checked(f"{tcpbench} -s {NET_TCP_PORT} >/dev/null 2>&1 </dev/null &")
    time.sleep(1)
    sack = _lan_tcp_sack(port, mac)
    node.run("pkill -x tcpbench")
    want = (NET_SACK_GAP, NET_SACK_GAP + NET_SACK_LEN)
    ok = sack is not None and sack[0] and sack[1] == want
    failures += not ok
    log(f"{'PASS' if ok else 'FAIL'}  em1 TCP permits SACK and acknowledges out of order "
        f"data with a SACK block {want} ({sack})\n")

    oerrs = "netstat -in | awk '$1 == \"em1\" { print $8; exit }'"
    oerrs_before = node.run_checked(oerrs).output.strip()
    send_first = batches("send")
    inflight = _lan_tcp_inflight(port, mac, lambda: node.run_checked(
        f"{tcpbench} -c {NET_HOST_IP} {NET_TCP_SINK_PORT} 20 >/dev/null 2>&1 </dev/null &"))
    node.run("pkill -x tcpbench")
    send_last = batches("send")
    oerrs_after = node.run_checked(oerrs).output.strip()
    failures += batch_check("send", "a TCP burst", send_first, send_last)
    ok = inflight is not None and inflight >= NET_MIN_INFLIGHT
    failures += not ok
    log(f"{'PASS' if ok else 'FAIL'}  em1 TCP keeps at least {NET_MIN_INFLIGHT} bytes "
        f"in flight ({inflight})\n")
    # A full send queue of TCP is one burst: the interface must queue all of
    # it, not drop packets (output errors) while the buffer pool has room.
    ok = oerrs_before == oerrs_after
    failures += not ok
    log(f"{'PASS' if ok else 'FAIL'}  em1 drops no packets of a TCP burst "
        f"(output errors {oerrs_before} -> {oerrs_after})\n")

    _lan_arp_request(port, mac, NET_ECHO_IP)
    _lan_arp_request(port, NET_HOST_MAC, NET_OTHER_IP)
    time.sleep(1)
    arp = node.run("arp -an").output
    ok = NET_OTHER_IP in arp
    failures += not ok
    log(f"{'PASS' if ok else 'FAIL'}  em1 adds an ARP entry for a request from "
        f"a different host\n{arp}\n")
    ok = NET_ECHO_IP not in arp
    failures += not ok
    log(f"{'PASS' if ok else 'FAIL'}  em1 ignores a broadcast frame with its own "
        f"source address\n")
    return failures


# The network cards of the card check: (name, the QEMU device and its
# options, the network of QEMU user networking, the last byte of the MAC
# address). There is one card for each driver that QEMU has a device for,
# and two virtio-net cards (both transports). QEMU user networking gives
# the guest the address .15 with DHCP, and the host (127.0.0.1) is the
# gateway .2. QEMU has no device for 3c90x, atl2, dec21140A, dpeth,
# ip1000, rtl8169 and vt6105. The QEMU pcnet device is not in the list: the
# lance driver stops because alloc_contig() gets no memory below 16 MB on
# amd64.
NET_CARDS = [
    ("virtio-net modern", "virtio-net-pci,disable-legacy=on", "10.0.3", 0x30),
    ("virtio-net transitional", "virtio-net-pci", "10.0.4", 0x31),
    ("rtl8139", "rtl8139", "10.0.5", 0x32),
    ("dp8390 (NE2000 PCI)", "ne2k_pci", "10.0.6", 0x33),
    ("fxp (82558B)", "i82558b", "10.0.7", 0x34),
]
NET_CARD_SLOT = 0x18  # the PCI slot of the first card (the disks are at 0x10 and 0x11)


# The halt suite: the number of halts, the busy processes, and the time until the
# node must be off.
HALT_RUNS = 12
HALT_PROCESSES = 40
HALT_SECONDS = 60


def _halt(cfg: Config, node: Node, log) -> int:
    """Halt the node while many processes use files (halt_busy.c gives the root
    cause that this finds). The race is rare, thus halt the node HALT_RUNS times.
    'halt -q' does not wait for the end of the processes: PM kills them just
    before VFS closes all files. Return the number of failures.
    """
    failures = 0
    node.push([cfg.guest_dir / "regress" / "halt_busy.c"], "/root")
    node.run_checked("cd /root && cc -o halt_busy halt_busy.c && sync")
    for i in range(HALT_RUNS):
        start = node.machine.console_log.stat().st_size
        node.run_checked(f"/root/halt_busy {HALT_PROCESSES}")
        # The halt can kill the shell before it gives its status: on a slow host, the
        # start of a process takes some seconds.
        node.run("(sleep 2; /sbin/halt -q -p) </dev/null >/dev/null 2>&1 &")
        deadline = time.monotonic() + HALT_SECONDS
        console = ""
        while node.machine.running() and time.monotonic() < deadline:
            time.sleep(0.5)
            with open(node.machine.console_log, "rb") as f:
                f.seek(start)
                console = f.read().decode(errors="replace")
            if "panic" in console:
                break
        ok = not node.machine.running() and "panic" not in console
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  halt {i + 1} of {HALT_RUNS}: the node goes off "
            f"without a panic\n{console if not ok else ''}")
        node.machine.stop(force=True)
        node.start()
    return failures


KMESS_SECONDS = 20


IRQ_INIT_DELAY = 3


def _irq_init_rs(cfg: Config, node: Node, log) -> int:
    """Check that a service does not wait for RS after a fresh start.

    Issue: a node did not boot when e1000 started while RS read the
    executable of a different service. e1000 shared the IRQ line of the
    root disk, and waited for RS at the end of its initialization; RS waited
    for VFS, VFS for the disk, and the IRQ line stayed masked for e1000
    (irq_init_srv.c gives the root cause). Start irq_init_srv on the IRQ
    line of virtio_blk_0, the root disk; it waits IRQ_INIT_DELAY seconds in
    its initialization. In that time, start /service/hello, which no
    service read since the boot: RS must read it from the root disk. The
    second start must work, and soon after the delay. Return the number of
    failures.
    """
    title = ("a service does not wait for RS after a fresh start: a disk "
             "on a shared IRQ line does not stop")
    guest = cfg.guest_dir / "regress"
    irqs = node.run("cat /proc/interrupts", timeout=60).output.split("\n")
    irq = next((l.split()[0] for l in irqs
                if l.split()[2:3] == ["virtio_blk_0"]), None)
    if irq is None:
        log(f"FAIL  {title}\nFAIL: no IRQ of virtio_blk_0 in /proc/interrupts\n")
        return 1
    node.push([guest / "irq_init_srv.c"], "/root")
    node.run_checked(
        "cd /root && cc -static -D_MINIX_SYSTEM=1 -o irq_init_srv "
        "irq_init_srv.c -lsys && printf 'service irq_init_srv\\n{\\n"
        f"\\tsystem IRQCTL;\\n\\tirq {irq};\\n\\tipc SYSTEM rs vm ds pm;\\n}};\\n' "
        "> irq_init_srv.conf && printf 'service hello\\n{\\n"
        "\\tipc SYSTEM vfs rs vm ds pm;\\n};\\n' > hello.conf")
    began = time.monotonic()
    result = node.run("(minix-service up /root/irq_init_srv -config "
                      f"/root/irq_init_srv.conf -args '{irq} {IRQ_INIT_DELAY}' &); "
                      "sleep 1; minix-service up /service/hello -config "
                      "/root/hello.conf && echo started", timeout=60)
    took = time.monotonic() - began
    node.run("minix-service down hello; minix-service down irq_init_srv",
             timeout=60)
    ok = "started" in result.output and took < IRQ_INIT_DELAY + 10
    log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
    if not ok:
        log(f"FAIL: the start took {took:.1f} s: {result.output.strip()!r}\n")
    return 0 if ok else 1


def _kmess_crlf(cfg: Config, node: Node, log) -> int:
    """Check the line ends of the kernel messages on the console.

    Issue: TTY wrote the kernel messages with the output modes of the console
    terminal. getty clears OPOST while it waits for a login name: a kernel
    message then got no carriage return, and each line started below the end
    of the line before (kmsg_srv.c gives the root cause). Clear OPOST on the
    console (the first serial port), start a service that writes two kernel
    messages, and look for a carriage return before each line feed in the
    console log. Return the number of failures.
    """
    title = ("the kernel messages get a carriage return before each line feed "
             "on a console terminal without OPOST (getty clears it)")
    guest = cfg.guest_dir / "regress"
    node.push([guest / "kmsg_srv.c", guest / "kmsg_srv.conf"], "/root")
    node.run_checked("cd /root && cc -static -D_MINIX_SYSTEM=1 -o kmsg_srv "
                     "kmsg_srv.c -lsys")
    mark = f"crlf{os.getpid()}x{int(time.time())}"
    start = node.machine.console_log.stat().st_size
    node.run_checked("stty -opost < /dev/ttyu0 && minix-service up /root/kmsg_srv "
                     f"-config /root/kmsg_srv.conf -args {mark}")
    console = b""
    deadline = time.monotonic() + KMESS_SECONDS
    want = f"kmsg: {mark} line 2".encode()
    while time.monotonic() < deadline and want not in console:
        time.sleep(0.5)
        with open(node.machine.console_log, "rb") as f:
            f.seek(start)
            console = f.read()
    node.run("minix-service down kmsg_srv; stty opost < /dev/ttyu0")
    ok = f"kmsg: {mark} line 1\r\n".encode() in console and want in console
    log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
    if not ok:
        lines = [l for l in console.split(b"\n") if mark.encode() in l]
        log(f"FAIL: the console has {lines!r}\n")
    return 0 if ok else 1


def _net_cards(cfg: Config, node: Node, log) -> int:
    """Check the network drivers with the cards of NET_CARDS.

    Start the node again with the cards on QEMU user networks. Each card
    must get its address with DHCP, answer ping with a data pattern, and
    receive a file from an HTTP server on the host with no change. Then
    start the node again without the cards.

    The virtio-net cards are a modern card (virtio 1.0 only, PCI device
    1af4:1041) and a transitional card (1af4:1000). Issue: the driver took
    only 1af4:1000, and it used the legacy header of 10 bytes in front of
    each packet. A modern device (VIRTIO_F_VERSION_1) uses a header of 12
    bytes (virtio 1.0, section 5.1.6), thus each frame was 2 bytes off.

    The other cards check that each driver works with the packet batches
    of libnetdriver (docs/net-batching.md). Return the number of failures.
    """
    failures = 0
    data = secrets.token_bytes(512 * 1024)
    extra = []
    for i, (name, device, net, mac) in enumerate(NET_CARDS):
        extra += ["-netdev", f"user,id=card{i},net={net}.0/24",
                  "-device", (f"{device},netdev=card{i},mac=52:54:00:76:69:{mac:02x},"
                              f"addr={NET_CARD_SLOT + i:#x}")]
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "www"
        root.mkdir()
        (root / "data.bin").write_bytes(data)
        handler = functools.partial(_QuietHTTPHandler, directory=str(root))
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        node.machine.stop()
        try:
            node.start(extra=extra)
            ifconfig = node.run("ifconfig -a", timeout=60).output
            for name, _, net, mac in NET_CARDS:
                card = f"52:54:00:76:69:{mac:02x}"
                match = re.search(rf"^([a-z]+\d+):(?:(?!^\S).)*?address: {card}", ifconfig,
                                  re.M | re.S)
                ok = match is not None
                failures += not ok
                log(f"{'PASS' if ok else 'FAIL'}  the {name} card has an interface\n")
                if not ok:
                    log(ifconfig + "\n")
                    continue
                ifname = match.group(1)
                addr = node.run(f"i=0; while [ $i -lt 30 ]; do ifconfig {ifname} | "
                                f"grep -q 'inet {net}.15' && exit 0; sleep 1; "
                                "i=$((i+1)); done; exit 1", timeout=60)
                ok = addr.ok
                failures += not ok
                log(f"{'PASS' if ok else 'FAIL'}  {ifname} ({name}) gets {net}.15 with DHCP\n")
                if not ok:
                    continue
                ping = node.run(f"ping -c 3 -s 1400 -p a5 {net}.2", timeout=60)
                ok = ping.ok and " 0.0% packet loss" in ping.output
                failures += not ok
                log(f"{'PASS' if ok else 'FAIL'}  {ifname} ({name}) answers ping with "
                    f"1400 bytes of data\n{ping.output if not ok else ''}")
                url = f"http://{net}.2:{server.server_address[1]}/data.bin"
                node.run_checked(f"rm -rf /tmp/card && mkdir /tmp/card")
                get = node.run(f"cd /tmp/card && curl -sSO --max-time 60 {url}", timeout=120)
                same = False
                if get.ok:
                    pulled = Path(tmp) / f"pulled-{ifname}"
                    node.pull(["/tmp/card/data.bin"], pulled)
                    got = pulled / "data.bin"
                    same = got.exists() and got.read_bytes() == data
                ok = get.ok and same
                failures += not ok
                log(f"{'PASS' if ok else 'FAIL'}  {ifname} ({name}) receives {len(data)} "
                    f"bytes over TCP with no change\n{get.output if not ok else ''}")
        finally:
            server.shutdown()
            node.machine.stop()
            node.start()
    return failures


def _audio(cfg: Config, node: Node, log) -> int:
    """Check the hdaudio driver on the HD Audio controller of QEMU.

    Start the node again with the controller, start the driver, and read
    its messages on the console: the NetBSD drivers hdaudio, hdafg and
    audio attach, and hdafg finds the output and the input of the codec.
    Play a known signal on /dev/sound0 (harness/guest/audio/play.c), stop
    the driver, and stop the node, so that QEMU closes the WAV file. The
    WAV file must have the samples of the signal. Then start the node again
    without the controller. Return the number of failures.
    """
    wav = node.machine.run_dir / "audio.wav"
    frames = AUDIO_RATE // 2
    # audioplay(1) plays a WAV file with another signal. The silence after
    # the signal has the same function as in play.c.
    signal2 = audio_signal(2 * frames, AUDIOPLAY_SEED)
    signal_wav = node.machine.run_dir / "signal.wav"
    write_wav(signal_wav, signal2 + [0] * 9600)
    node.machine.stop()
    wav.unlink(missing_ok=True)
    try:
        node.start(extra=audio_qemu_args())
        audio_capture(node, wav)
        start = node.machine.console_log.stat().st_size
        up = node.run("minix-service up /service/hdaudio -major 138",
                      timeout=60)
        node.run_checked("rm -rf /tmp/audio")
        node.push([cfg.guest_dir / "audio"], "/tmp")
        node.push([signal_wav], "/tmp/audio")
        play = node.run("cd /tmp/audio && cc -o play play.c && "
                        f"./play /dev/sound0 {frames}", timeout=120)
        audioplay = node.run("audioplay /tmp/audio/signal.wav", timeout=120)
        audioctl = node.run("audioctl -a", timeout=60)
        # Two programs play at the same time: one plays 1000 in each sample,
        # the other 2000. The audio layer adds the tracks.
        mix = node.run(f"cd /tmp/audio && ./play /dev/sound0 {2 * AUDIO_RATE} 1000 & "
                       f"p=$!; cd /tmp/audio && ./play /dev/sound0 {2 * AUDIO_RATE} 2000 "
                       "&& wait $p", timeout=120)
        record = node.run("cd /tmp/audio && cc -o record record.c && "
                          f"./record /dev/sound0 {AUDIO_RATE}", timeout=120)
        select = node.run("cd /tmp/audio && cc -o select select.c && "
                          "./select /dev/sound0", timeout=120)
        mixerctl = node.run("mixerctl -a", timeout=60)
        down = node.run("minix-service down hdaudio", timeout=60)
        time.sleep(1)
        with open(node.machine.console_log, "rb") as f:
            f.seek(start)
            console = f.read().decode(errors="replace")
    finally:
        node.machine.stop()
        samples = wav_samples(wav) if wav.exists() else []
        node.start()
    log("".join(f"      {line}\n" for line in
                (audioplay.output + audioctl.output + mixerctl.output).splitlines()))
    for name, result in (("mix", mix), ("record", record), ("select", select)):
        log("".join(f"      {name}: {line}\n" for line in result.output.splitlines()))
    log(f"      play: {play.output.strip()}\n"
        f"      the WAV file has {len(samples)} samples\n")
    log("".join(f"      {line}\n" for line in console.splitlines()
                if line.startswith(("hdaudio", "hdafg", "audio"))))
    # (title, condition)
    checks = [
        ("the driver starts", up.ok),
        ("hdaudio attaches to the controller", "hdaudio0 at pci0" in console),
        ("hdafg attaches to the audio function group of the codec",
         "hdafg0 at hdaudio0" in console),
        # The pin configuration of the output of hda-duplex gives a speaker.
        ("hdafg finds the output and the line input of hda-duplex",
         re.search(r"hdafg0: DAC\d+ 2ch: Speaker", console) is not None
         and re.search(r"hdafg0: ADC\d+ .*Line In", console) is not None),
        ("audio attaches with playback and capture",
         re.search(r"audio0 at hdafg0: playback, capture", console) is not None),
        (f"a program plays {frames} frames on /dev/sound0", play.ok),
        ("the codec output has the samples of the program",
         audio_played(samples, audio_signal(2 * frames))),
        ("audioplay plays a WAV file", audioplay.ok),
        ("the codec output has the samples of the WAV file",
         audio_played(samples, signal2)),
        # The sound device keeps the format of the last program (audioplay).
        ("audioctl gives the properties and the format of the device",
         audioctl.ok and "properties=full_duplex" in audioctl.output
         and f"play.rate={AUDIO_RATE}" in audioctl.output),
        # The codec has no amplifiers (mixer=off): the mixer has only the
        # selection of the converters.
        ("two programs play at the same time, and the output is the sum",
         mix.ok and longest_run(samples, 3000) >= AUDIO_RATE // 5),
        ("a program records one second at the sample rate", record.ok),
        ("select gives the file as ready to write and to read", select.ok),
        ("mixerctl gives the controls of the codec",
         mixerctl.ok and "outputs.dacsel=DAC00" in mixerctl.output),
        ("the driver stops", down.ok),
        ("no panic", "panic" not in console),
    ]
    failures = 0
    for title, ok in checks:
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
        failures += not ok
    return failures


# The NVM Express disk of the nvme suite, and the marker region that
# harness/guest/nvme/nvme_rw.c writes (MARKER_OFFSET, MARKER_SIZE, MARKER_SEED).
NVME_DISK_SIZE = 64 << 20
NVME_MARKER = (48 << 20, 64 << 10, 0x5a)
NVME_DEVICE = "/dev/minix/c2d0"
NVME_MAJOR = 10  # CTRLR(2) of <minix/dmap.h>: the major of c2
NVME_BLOCKTEST = "rw,sector=512,min_read=512,element=2,max=4194304"


def nvme_pattern(offset: int, size: int, seed: int) -> bytes:
    """The bytes that nvme_rw.c writes at 'offset' (function pattern())."""
    return bytes(((pos * 7 + (pos >> 9) * 13 + seed * 31) & 0xff)
                 for pos in range(offset, offset + size))


def _nvme(cfg: Config, node: Node, log) -> int:
    """Check the nvme driver on the NVM Express controller of QEMU.

    Start the node again with a second disk on an NVM Express controller.
    /etc/rc.disks must start a driver for it during the boot, before the mount
    of /usr. Then start the driver of the test in its place. blocktest sends requests with all kinds of
    buffers to the driver. harness/guest/nvme/nvme_rw.c writes and reads
    patterns through the block device. After a restart of the driver, the
    patterns must be there; then MFS on the disk must keep a file across a
    remount. When the driver stops, the controller must have written the
    marker region to the disk image on the host. Last, boot the node with
    its system disk on an NVM Express controller (mxh up --root-bus nvme).
    Return the number of failures.
    """
    disk = node.machine.run_dir / "nvme.img"
    label = "nvme_1"
    # devfs adds the node of the disk when the driver runs.
    up_cmd = (f"minix-service up /service/nvme -major {NVME_MAJOR} -label {label} "
              f"-args instance=0 && i=0; while [ ! -b {NVME_DEVICE} ] && "
              f"[ $i -lt 20 ]; do sleep 1; i=$((i+1)); done; [ -b {NVME_DEVICE} ]")
    node.machine.stop()
    with open(disk, "wb") as f:
        f.truncate(NVME_DISK_SIZE)
    extra = ["-drive", f"file={disk},if=none,id=nvme1,format=raw,cache=writethrough",
             "-device", "nvme,drive=nvme1,serial=mxh-nvme1"]
    root_bus = node.root_bus()
    try:
        node.start(extra=extra)
        at_boot = node.run("lsblk && [ -b /dev/nda0 ] && "
                           "minix-service down nvme_0", timeout=60)
        start = node.machine.console_log.stat().st_size
        up = node.run(up_cmd, timeout=60)
        blocktest = node.run(
            "cd /usr/tests/minix-posix/blocktest && . ./support.sh && "
            f"block_test {NVME_DEVICE} '{NVME_BLOCKTEST}'", timeout=600)
        node.run_checked("rm -rf /tmp/nvme")
        node.push([cfg.guest_dir / "nvme"], "/tmp")
        write = node.run(f"cd /tmp/nvme && cc -o nvme_rw nvme_rw.c && "
                         f"./nvme_rw {NVME_DEVICE} write", timeout=300)
        restart = node.run(f"minix-service down {label} && sleep 1 && {up_cmd}",
                           timeout=60)
        verify = node.run(f"/tmp/nvme/nvme_rw {NVME_DEVICE} verify", timeout=300)
        # MFS in the first 32 MB; the marker region is at 48 MB.
        mfs = node.run(
            f"mkfs.mfs -b 8192 {NVME_DEVICE} && mkdir -p /mnt/nvme && "
            f"mount {NVME_DEVICE} /mnt/nvme && "
            "dd if=/dev/random of=/mnt/nvme/f bs=64k count=32 2>/dev/null && "
            "a=`cksum < /mnt/nvme/f` && umount /mnt/nvme && "
            # Without -r, fsck_mfs repairs nothing and its exit status is 0
            # also when it finds errors. A clean check prints only these lines.
            f"fsck_mfs {NVME_DEVICE} </dev/null > /tmp/nvme/fsck.out 2>&1 && "
            "! grep -Ev '^Checking |^ *$|^blocksize|^ *[0-9]+ +[A-Z][a-z]' "
            "/tmp/nvme/fsck.out && "
            f"mount {NVME_DEVICE} /mnt/nvme && "
            "b=`cksum < /mnt/nvme/f` && umount /mnt/nvme && "
            'echo "$a / $b" && [ "$a" = "$b" ]', timeout=300)
        down = node.run(f"minix-service down {label}", timeout=60)
        time.sleep(1)
        with open(node.machine.console_log, "rb") as f:
            f.seek(start)
            console = f.read().decode(errors="replace")
    finally:
        node.machine.stop()
    with open(disk, "rb") as f:
        f.seek(NVME_MARKER[0])
        marker = f.read(NVME_MARKER[1])

    # Boot with the system disk on an NVM Express controller.
    boot = None
    try:
        node.set_root_bus("nvme")
        node.start()
        boot = node.run("grep '^3 ' /proc/dmap && df / && "
                        "echo nvme > /root/nvme-boot && sync && cat /root/nvme-boot",
                        timeout=60)
        node.run("rm -f /root/nvme-boot", timeout=60)
    finally:
        node.machine.stop()
        node.set_root_bus(root_bus)
        node.start()
    disk.unlink(missing_ok=True)

    for name, result in (("at boot", at_boot), ("up", up),
                         ("blocktest", blocktest), ("write", write),
                         ("restart", restart), ("verify", verify), ("mfs", mfs),
                         ("down", down)):
        log("".join(f"      {name}: {line}\n" for line in result.output.splitlines()))
    log("".join(f"      {line}\n" for line in console.splitlines()
                if line.startswith(("nvme", "BLOCKTEST"))))
    if boot is not None:
        log("".join(f"      boot: {line}\n" for line in boot.output.splitlines()))
    checks = [
        ("the boot starts a driver for a disk that is not the root disk", at_boot.ok),
        ("the driver starts", up.ok),
        ("the driver identifies the controller and namespace 1",
         re.search(r"nvme: .*, \d+ blocks of \d+ bytes", console) is not None),
        ("blocktest passes", blocktest.ok),
        ("writes and reads through the block device keep the data", write.ok),
        ("the driver restarts", restart.ok),
        ("the data is on the disk after a restart of the driver", verify.ok),
        ("MFS on the disk keeps a file across a remount, and fsck finds no error",
         mfs.ok),
        ("the driver stops", down.ok),
        ("the disk image on the host has the marker region",
         marker == nvme_pattern(*NVME_MARKER)),
        ("the node boots with its system disk on NVM Express (nvme_0 is c0d0)",
         boot is not None and boot.ok and "nvme_0" in boot.output),
        ("no panic", "panic" not in console),
    ]
    failures = 0
    for title, ok in checks:
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
        failures += not ok
    return failures


# The USB devices of the usb suite. QEMU gives a key event to the keyboard
# that was added last, and a relative motion to the mouse that was added
# last. The tablet takes the absolute motion. (QMP input-send-event with a
# "device" argument selects a display, not an input device; QEMU 10.2 aborts
# when the device is not a display.)
USB_QEMU_ARGS = ["-device", "qemu-xhci,id=xhci",
                 "-device", "usb-tablet,id=utab,bus=xhci.0",
                 "-device", "usb-mouse,id=umouse,bus=xhci.0",
                 "-device", "usb-kbd,id=ukbd,bus=xhci.0"]
USB_KBD = "usb-kbd,id=ukbd,bus=xhci.0"
# The logical maximum of the axes of the QEMU tablet. The driver scales an
# absolute axis to 0..INPUT_ABS_MAX (minix/input.h), also 32767.
USB_TABLET_MAX = 32767
INPUT_ABS_MAX = 32767


def _usb_key(node: Node, key: str, down: bool) -> None:
    node.send_input([{"type": "key", "data": {
        "down": down, "key": {"type": "qcode", "data": key}}}])
    time.sleep(0.05)



# The disk of the pkg-install suite: an NVM Express disk (c2d0), because
# /etc/rc.disks starts a driver for it during the boot.
PKG_INSTALL_DISK_SIZE = 4 << 30
PKG_INSTALL_DEVICE = "/dev/nda0"

# Install all packages with pkg(8) of the node into an empty root on the
# disk, as an installer does. Then check the result. REPO is the copy of the
# repository on the disk, ROOT the new root.
PKG_INSTALL = r"""
set -e
REPO=/mnt/pkg/repo ROOT=/mnt/pkg/root
mkdir -p /mnt/pkg/conf $ROOT
echo "minix: { url: \"file://$REPO\", enabled: yes, signature_type: none }" \
    >/mnt/pkg/conf/minix.conf
export ASSUME_ALWAYS_YES=yes
P="pkg -r $ROOT -o REPOS_DIR=/mnt/pkg/conf -o PKG_CACHEDIR=/mnt/pkg/cache -o RUN_SCRIPTS=no"
$P update -q
names=$($P rquery -a %n)
echo "packages: $(echo $names | wc -w | tr -d ' ')"
$P install -q $names
echo "installed: $($P query -a %n | wc -l | tr -d ' ')"
$P check -q -s -a && echo "check -s: ok"
$P check -q -d -a -n && echo "check -d: ok"
echo "files: $($P query -a %Fp | wc -l | tr -d ' ')"
"""

# Compare the programs and libraries of the new root with the system of the
# node, which comes from the sets of the same build. Print each file that is
# different or missing.
PKG_INSTALL_COMPARE = r"""
ROOT=/mnt/pkg/root
n=0 bad=0
for dir in /bin /sbin /usr/bin /usr/sbin /usr/lib /usr/libexec /service
do	for f in $(cd $dir && find . -type f | sed 's|^\./||')
	do	n=$((n + 1))
		if ! cmp -s "$dir/$f" "$ROOT$dir/$f"
		then	echo "different: $dir/$f"; bad=$((bad + 1))
		fi
	done
done
echo "compared: $n, different: $bad"
[ $bad -eq 0 ]
"""


def _pkg_install(cfg: Config, node: Node, log) -> int:
    """Install all packages of the last amd64 SMP build with pkg(8) on the node.

    Start the node again with a second, empty disk. Make a UFS file system on
    it, copy the repository of 'mxh build packages' to it, and install all
    packages into an empty root with pkg of the node, as an installer does.
    pkg must find no changed file and no missing dependency, and the programs
    and libraries must be equal to the system of the node (from the sets of
    the same build). Last, run programs of the new root in a chroot, and
    remove all packages. Return the number of failures.
    """
    repo = packages.repository(cfg, "amd64", True)
    if not (repo / "packagesite.pkg").is_file():
        raise HarnessError(f"no repository in {repo}: run 'mxh build packages' first")
    disk = node.machine.run_dir / "pkg-install.img"
    node.machine.stop()
    with open(disk, "wb") as f:
        f.truncate(PKG_INSTALL_DISK_SIZE)
    extra = ["-drive", f"file={disk},if=none,id=pkgdisk,format=raw,cache=unsafe",
             "-device", "nvme,drive=pkgdisk,serial=mxh-pkgdisk"]
    try:
        node.start(extra=extra)
        fs = node.run(f"newfs -L pkg {PKG_INSTALL_DEVICE} >/dev/null && mkdir -p /mnt/pkg && "
                      f"mount -t ufs {PKG_INSTALL_DEVICE} /mnt/pkg && df -k /mnt/pkg",
                      timeout=300)
        if fs.ok:
            node.run_checked("rm -rf /mnt/pkg/repo")
            # push names the directory in the guest by the name on the host.
            node.push([repo], "/mnt/pkg")
            node.run_checked(f"mv /mnt/pkg/{repo.name} /mnt/pkg/repo")
        install = node.run(PKG_INSTALL, timeout=1800)
        compare = node.run(PKG_INSTALL_COMPARE, timeout=1800)
        # The new root has no /dev of its own: mount a devfs there for pkg.
        chroot = node.run("mount -t devfs none /mnt/pkg/root/dev && "
                          "chroot /mnt/pkg/root /bin/sh -c 'uname -s && "
                          "echo \"int main(void) { return 0; }\" >/tmp/t.c && "
                          "cc -o /tmp/t /tmp/t.c && /tmp/t && rm /tmp/t /tmp/t.c && "
                          "pkg info -q minix-pkg'; s=$?; umount /mnt/pkg/root/dev; exit $s",
                          timeout=300)
        remove = node.run("ASSUME_ALWAYS_YES=yes pkg -r /mnt/pkg/root -o RUN_SCRIPTS=no "
                          "delete -q -a && pkg -r /mnt/pkg/root query -a %n | wc -l && "
                          "find /mnt/pkg/root -type f | grep -v '^/mnt/pkg/root/var/db/pkg/' | "
                          "wc -l && find /mnt/pkg/root -type f | "
                          "grep -v '^/mnt/pkg/root/var/db/pkg/' | head -20", timeout=900)
        node.run("umount /mnt/pkg", timeout=120)
    finally:
        node.machine.stop()
        disk.unlink(missing_ok=True)
        node.start()

    for name, result in (("fs", fs), ("install", install), ("compare", compare),
                         ("chroot", chroot), ("remove", remove)):
        log("".join(f"      {name}: {line}\n" for line in result.output.splitlines()[-40:]))
    count = len(list(repo.glob("minix-*.pkg")))
    left = remove.output.split()
    checks = [
        ("a UFS file system on the second disk", fs.ok),
        (f"pkg of the node installs all {count} packages into an empty root",
         install.ok and f"installed: {count}" in install.output),
        ("pkg check finds no changed file", "check -s: ok" in install.output),
        ("pkg check finds no missing dependency", "check -d: ok" in install.output),
        ("the programs and libraries are equal to the system from the sets", compare.ok),
        ("programs of the new root run, and its cc makes a program", chroot.ok),
        ("pkg removes all packages and their files",
         remove.ok and left[:2] == ["0", "0"]),
    ]
    failures = 0
    for title, ok in checks:
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
        failures += not ok
    return failures


class _FakeJenkins(http.server.BaseHTTPRequestHandler):
    """The part of the API of Jenkins that 'mxh publish --jenkins' uses: the
    last stable build of a job, and its artifacts. 'build' is the build."""
    build: dict = {}
    artifacts: Path = Path()

    def log_message(self, *args) -> None:
        pass

    def do_GET(self) -> None:
        number, ref = self.build["number"], self.build["ref"]
        files = sorted(p.name for p in self.artifacts.iterdir())
        path = urllib.parse.unquote(urllib.parse.urlsplit(self.path).path)
        prefix = f"/job/minix-cs/{number}/artifact/packages/minix-amd64-smp/"
        if path == "/job/minix-cs/lastStableBuild/api/json":
            body = json.dumps({
                "number": number, "timestamp": 1798000000000 + number * 1000,
                "result": "SUCCESS",
                "actions": [{}, {"parameters": [{"name": "REF", "value": ref}]}],
                "artifacts": [{"relativePath": f"packages/minix-amd64-smp/{f}"}
                              for f in files]}).encode()
        elif path.startswith(prefix) and path[len(prefix):] in files:
            body = (self.artifacts / path[len(prefix):]).read_bytes()
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def _publish_from_jenkins(cfg: Config, repo: Path, www: Path, key: Path, check) -> int:
    """Check 'mxh publish --jenkins' with a fake Jenkins server that has the
    packages of repo as the artifacts of its builds. Return 0: check() counts
    the failures."""
    handler = type("Handler", (_FakeJenkins,), {"build": {"number": 7, "ref": "master"},
                                                 "artifacts": repo})
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_address[1]}"
    try:
        # The first run is with a state directory that is not there, as in
        # the new checkout of the account mxhsign.
        fresh = dataclasses.replace(cfg, state=www.parent / "new-state")
        release = packages.publish_from_jenkins(fresh, url, "minix-cs", www, "amd64", key)
        latest = www / "amd64" / "latest"
        check("publish --jenkins publishes the packages of the last stable build",
              release is not None and latest.resolve() == release and
              release.name.endswith("-b7") and
              (release / "BUILD").read_text() == "7\n" and
              len(list(release.glob("minix-*.pkg"))) == len(list(repo.glob("minix-*.pkg"))))
        again = packages.publish_from_jenkins(cfg, url, "minix-cs", www, "amd64", key)
        check("publish --jenkins does not publish the same build again",
              again is None and latest.resolve() == release)
        handler.build = {"number": 8, "ref": "feature"}
        try:
            packages.publish_from_jenkins(cfg, url, "minix-cs", www, "amd64", key)
            refused = False
        except HarnessError:
            refused = True
        check("publish --jenkins refuses a build of a branch that is not master",
              refused and latest.resolve() == release)
    finally:
        server.shutdown()
    return 0


def _pkg_publish(cfg: Config, node: Node, log) -> int:
    """Publish the packages of the last amd64 SMP build as signed releases,
    and use them with pkg of the node over HTTP.

    The host makes two test keys and publishes two releases with 'mxh
    publish': the second release must use hard links for the packages that
    did not change, and 'latest' must point to it. A third release has a
    package with a changed byte, and a fourth one is signed with the key that
    the node does not trust. A Python HTTP server on the host gives the
    releases. pkg of the node trusts the fingerprint of the first key only.
    It must get the catalogue of 'latest' and a package, and refuse the
    changed package, the catalogue of the other key, and the catalogue of a
    key whose fingerprint is revoked. Return the number of failures.
    """
    repo = packages.repository(cfg, "amd64", True)
    if not (repo / "packagesite.pkg").is_file():
        raise HarnessError(f"no repository in {repo}: run 'mxh build packages' first")
    failures = 0

    def check(title: str, ok: bool, output: str = "") -> None:
        nonlocal failures
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
        if not ok and output:
            log("".join(f"      {line}\n" for line in output.splitlines()[-20:]))

    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        tmp = Path(tmp)
        www = tmp / "www"
        good = packages.make_key(cfg, tmp / "keys" / "good.key")
        packages.make_key(cfg, tmp / "keys" / "other.key")
        first = packages.publish(cfg, repo, www, "amd64", tmp / "keys" / "good.key", "r1")
        second = packages.publish(cfg, repo, www, "amd64", tmp / "keys" / "good.key", "r2")
        name = sorted(p.name for p in second.glob("minix-*.pkg"))[0]
        check("the second release has hard links to the packages of the first",
              (second / name).stat().st_ino == (first / name).stat().st_ino)
        check("'latest' points to the second release",
              (www / "amd64" / "latest").resolve() == second)
        failures += _publish_from_jenkins(cfg, repo, www, tmp / "keys" / "good.key", check)
        # A package with a changed byte, in a release of its own.
        bad = www / "amd64" / "changed"
        shutil.copytree(second, bad)
        victim = next(bad.glob("minix-ufs-*.pkg"))
        victim.unlink()
        data = bytearray(next(second.glob("minix-ufs-*.pkg")).read_bytes())
        data[len(data) // 2] ^= 0xff
        victim.write_bytes(data)
        packages.publish(cfg, repo, tmp / "other", "amd64", tmp / "keys" / "other.key", "o1")
        shutil.copytree(tmp / "other" / "amd64" / "o1", www / "amd64" / "other")

        handler = functools.partial(_QuietHTTPHandler, directory=str(www))
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            _guest_wan(node)
            url = f"http://{HOST_FROM_GUEST}:{server.server_address[1]}/amd64"
            node.run_checked("rm -rf /tmp/pub && mkdir -p /tmp/pub/keys/trusted "
                             "/tmp/pub/keys/revoked /tmp/pub/root /tmp/pub/conf")
            node.push([good], "/tmp/pub")
            node.run_checked(f"printf '{packages.fingerprint(good)}' "
                             ">/tmp/pub/keys/trusted/good")

            def pkg(release: str, command: str) -> tuple[bool, str]:
                conf = (f'minix: {{ url: "{url}/{release}", enabled: yes, '
                        'signature_type: "fingerprints", fingerprints: "/tmp/pub/keys" }')
                result = node.run(
                    f"echo '{conf}' >/tmp/pub/conf/minix.conf && "
                    "rm -rf /tmp/pub/root/var/db/pkg /tmp/pub/cache && "
                    "ASSUME_ALWAYS_YES=yes pkg -r /tmp/pub/root -o REPOS_DIR=/tmp/pub/conf "
                    f"-o PKG_CACHEDIR=/tmp/pub/cache {command}", timeout=600)
                return result.ok, result.output

            # pkg update ends with status 0 also if it refuses the catalogue:
            # rquery tells if pkg has the catalogue.
            usable = (" && pkg -r /tmp/pub/root -o REPOS_DIR=/tmp/pub/conf "
                      "-o PKG_CACHEDIR=/tmp/pub/cache rquery %n minix-ufs | grep minix-ufs")
            ok, out = pkg("latest", "update -f" + usable)
            check("pkg gets the catalogue of 'latest' and accepts its signature", ok, out)
            ok, out = pkg("latest", "update -f && pkg -r /tmp/pub/root -o REPOS_DIR=/tmp/pub/conf "
                          "-o PKG_CACHEDIR=/tmp/pub/cache fetch -y -q minix-ufs && "
                          "ls /tmp/pub/cache | grep minix-ufs-")
            check("pkg gets a package of the release", ok, out)
            ok, out = pkg("changed", "update -f && pkg -r /tmp/pub/root -o REPOS_DIR=/tmp/pub/conf "
                          "-o PKG_CACHEDIR=/tmp/pub/cache fetch -y -q minix-ufs")
            check("pkg refuses a package with a changed byte",
                  not ok and "checksum" in out.lower(), out)
            ok, out = pkg("other", "update -f" + usable)
            check("pkg refuses a catalogue that a key without trust signed",
                  not ok and "No trusted" in out, out)
            # A revoked fingerprint counts also if it is in trusted.
            node.run_checked("cp /tmp/pub/keys/trusted/good /tmp/pub/keys/revoked/good")
            ok, out = pkg("latest", "update -f" + usable)
            check("pkg refuses a catalogue of a revoked key",
                  not ok and "revoked" in out.lower(), out)
        finally:
            server.shutdown()
            node.run("rm -rf /tmp/pub")
    return failures


def _usb(cfg: Config, node: Node, log) -> int:
    """Check the xhci driver with the USB keyboard, mouse and tablet of QEMU.

    Start the node again with an xHCI controller and the three devices. The
    boot ramdisk starts the driver when it finds the controller. Read the
    events of /dev/kbdmux0 and /dev/sysmouse (harness/guest/usb/inputread.c)
    while the host sends keys, a held key (the driver repeats it), relative
    motion, buttons and absolute motion. Then remove the keyboard and add it
    again: the driver must find the new device. Return the number of
    failures.
    """
    node.machine.stop()
    start = node.machine.console_log.stat().st_size \
        if node.machine.console_log.exists() else 0
    events = again = tablet = ""
    hotplug = down = alive = restart = None
    try:
        node.start(extra=USB_QEMU_ARGS)
        node.run_checked("rm -rf /tmp/usb")
        node.push([cfg.guest_dir / "usb"], "/tmp")
        node.run_checked("cd /tmp/usb && cc -o inputread inputread.c")

        def read_events(seconds: int, send) -> str:
            node.run(f"cd /tmp/usb && (./inputread {seconds} /dev/kbdmux0 /dev/sysmouse "
                     "> events.out 2>&1 &) ; sleep 1")
            send()
            time.sleep(1)
            return node.run(f"sleep {seconds}; cat /tmp/usb/events.out",
                            timeout=seconds + 60).output

        def send_all():
            for key in ("a", "shift", "b"):
                _usb_key(node, key, True)
            for key in ("b", "shift", "a"):
                _usb_key(node, key, False)
            _usb_key(node, "c", True)
            time.sleep(2.0)
            _usb_key(node, "c", False)
            node.send_input([{"type": "rel", "data": {"axis": "x", "value": 5}},
                             {"type": "rel", "data": {"axis": "y", "value": -3}}])
            time.sleep(0.1)
            for button in ("left", "right"):
                for down in (True, False):
                    node.send_input([{"type": "btn", "data": {"down": down,
                                                              "button": button}}])
                    time.sleep(0.1)
            for x, y in ((8192, 8192), (24576, 16384)):
                node.send_input([{"type": "abs", "data": {"axis": "x", "value": x}},
                                 {"type": "abs", "data": {"axis": "y", "value": y}}])
                time.sleep(0.1)

        events = read_events(8, send_all)

        # The tablet is the first tablet slot: /dev/input/event8.
        node.push([cfg.guest_dir / "input"], "/tmp")
        node.run_checked("cd /tmp/input && cc -o evdevread evdevread.c")
        node.run("cd /tmp/input && (./evdevread 3 /dev/input/event8 > ev.out 2>&1 &); sleep 1")
        # Values that differ from the last position: the driver sends changes.
        node.send_input([{"type": "abs", "data": {"axis": "x", "value": 4096}},
                         {"type": "abs", "data": {"axis": "y", "value": 12288}}])
        tablet = node.run("sleep 4; cat /tmp/input/ev.out", timeout=60).output

        def replug():
            with Qmp(node.machine.qmp_sock) as qmp:
                qmp.execute("device_del", id="ukbd")
            time.sleep(1)
            with Qmp(node.machine.qmp_sock) as qmp:
                qmp.execute("device_add", driver="usb-kbd", id="ukbd", bus="xhci.0")
            time.sleep(2)
            _usb_key(node, "d", True)
            _usb_key(node, "d", False)

        hotplug = read_events(6, replug)

        # Stop the driver, then press a key. The controller shares its
        # interrupt line with other devices (an e1000 on IRQ 10). If the
        # driver stops the controller but leaves its interrupt enabled, the
        # key gives an interrupt that no driver acknowledges: the line stays
        # asserted, and the system does nothing but take interrupts. Then
        # start the driver again.
        down = node.run("minix-service down xhci", timeout=60)
        _usb_key(node, "c", True)
        _usb_key(node, "c", False)
        try:
            alive = node.run("sleep 2; echo alive", timeout=30)
        except HarnessError as err:
            alive = None
            log(f"      after the stop: {err}\n")
        restart = node.run("minix-service up /service/xhci -label xhci; sleep 3",
                           timeout=60)

        def key_again():
            _usb_key(node, "e", True)
            _usb_key(node, "e", False)

        again = read_events(4, key_again)
        time.sleep(1)
        with open(node.machine.console_log, "rb") as f:
            f.seek(start)
            console = f.read().decode(errors="replace")
    finally:
        node.machine.stop()
        node.start()

    def parse_timed(text: str) -> list[tuple]:
        return [tuple([m.group(1)] + [int(v) for v in m.groups()[1:]])
                for m in re.finditer(r"/dev/(\w+) page (\d+) code (\d+) value (-?\d+) "
                                     r"flags (\d+) ms (\d+)", text)]

    def parse(text: str) -> list[tuple]:
        return [event[:-1] for event in parse_timed(text)]

    def has_sequence(got: list[tuple], want: list[tuple]) -> bool:
        i = 0
        for event in got:
            if i < len(want) and event == want[i]:
                i += 1
        return i == len(want)

    got = parse(events)
    log("".join(f"      {line}\n" for line in console.splitlines() if line.startswith("xhci")))
    log("".join(f"      events: {line}\n" for line in events.splitlines()))
    log("".join(f"      hotplug: {line}\n" for line in (hotplug or "").splitlines()))
    log("".join(f"      tablet: {line}\n" for line in tablet.splitlines()))
    # The times of the press events of the held key, in guest milliseconds:
    # the first repeat comes after the delay (500 ms), the next repeats
    # every 33 ms (HID_REPEAT_DELAY and HID_REPEAT_RATE in hid.c). The
    # check uses the clock of the guest, because the host can delay the
    # guest.
    held = [e[-1] for e in parse_timed(events) if e[:-1] == ("kbdmux0", 7, 6, 1, 0)]
    gaps = [b - a for a, b in zip(held[1:], held[2:])]
    log(f"      held key: {len(held)} press events, delay "
        f"{held[1] - held[0] if len(held) > 1 else None} ms, gaps {gaps}\n")
    def scaled(v: int) -> int:
        return v * INPUT_ABS_MAX // USB_TABLET_MAX
    checks = [
        ("the driver finds the keyboard, the tablet and the mouse",
         len(re.findall(r"xhci: port \d+ interface 0: (keyboard|absolute pointer|"
                        r"relative pointer)", console)) >= 3),
        ("key presses and releases come in order, with the modifier key",
         has_sequence(got, [("kbdmux0", 7, 4, 1, 0), ("kbdmux0", 7, 225, 1, 0), ("kbdmux0", 7, 5, 1, 0),
                            ("kbdmux0", 7, 5, 0, 0), ("kbdmux0", 7, 225, 0, 0),
                            ("kbdmux0", 7, 4, 0, 0)])),
        ("a held key repeats after 450 to 650 ms, then every 20 to 60 ms",
         len(held) >= 4 and 450 <= held[1] - held[0] <= 650 and
         20 <= statistics.median(gaps) <= 60 and ("kbdmux0", 7, 6, 0, 0) in got),
        ("relative motion and two buttons of the mouse",
         has_sequence(got, [("sysmouse", 1, 48, 5, 4), ("sysmouse", 1, 49, -3, 4),
                            ("sysmouse", 9, 1, 1, 0), ("sysmouse", 9, 1, 0, 0),
                            ("sysmouse", 9, 2, 1, 0), ("sysmouse", 9, 2, 0, 0)])),
        ("the tablet gives absolute positions, scaled to 0..INPUT_ABS_MAX",
         has_sequence(got, [("sysmouse", 1, 48, scaled(8192), 0),
                            ("sysmouse", 1, 49, scaled(8192), 0),
                            ("sysmouse", 1, 48, scaled(24576), 0),
                            ("sysmouse", 1, 49, scaled(16384), 0)])),
        # EV_ABS (3) ABS_X and ABS_Y in one report, then SYN_REPORT.
        ("the tablet gives EV_ABS X and Y in one report on its evdev device",
         f"event8 type 3 code 0 value {scaled(4096)}\nevent8 type 3 code 1 value "
         f"{scaled(12288)}\nevent8 type 0 code 0 value 0" in tablet),
        ("the driver sees the removal of the keyboard",
         re.search(r"xhci: port \d+: device removed", console) is not None),
        ("a keyboard that is added again works",
         has_sequence(parse(hotplug or ""), [("kbdmux0", 7, 7, 1, 0), ("kbdmux0", 7, 7, 0, 0)])),
        ("the driver stops, and the system then answers (no interrupt storm)",
         down is not None and down.ok and alive is not None and alive.ok
         and "alive" in alive.output),
        ("the driver starts again and the keyboard works",
         restart is not None and restart.ok and
         has_sequence(parse(again), [("kbdmux0", 7, 8, 1, 0), ("kbdmux0", 7, 8, 0, 0)])),
        ("no panic", "panic" not in console),
    ]
    failures = 0
    for title, ok in checks:
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
        failures += not ok
    return failures


# The USB stick of the usb suite: an MBR with one partition at sector
# USB_DISK_PART, a marker in the first sector of the partition, and a
# sector that the guest writes.
USB_DISK_MB = 32
USB_DISK_PART = 2048
USB_DISK_MARK = b"MINIX-CS USB DISK MARKER"
USB_DISK_WRITE = 3000
USB_DISK_WRITTEN = b"WRITTEN BY THE GUEST"


def _usb_disk(cfg: Config, node: Node, log) -> int:
    """Check USB mass storage with hotplug.

    Start the node again with an xHCI controller and no device. Add a QEMU
    USB stick with QMP: xhci adds the device to devman, devmand starts
    usb_storage for the interface of class 8, and devfs makes the node
    /dev/daN when usb_storage has the device. Read the marker, write a
    sector, and remove the stick: the node must go. Then add the stick
    again: the node must come again, and the host must see the sector that
    the guest wrote. Return the number of failures.
    """
    def disk_names() -> list[str]:
        out = node.run("ls /dev", timeout=60).output
        return sorted(n for n in out.split() if re.fullmatch(r"da\d+", n))

    def wait_disk(present: bool, seconds: int) -> list[str]:
        deadline = time.monotonic() + seconds
        while True:
            names = disk_names()
            if bool(names) == present or time.monotonic() > deadline:
                return names
            time.sleep(1)

    def read_mark(name: str) -> str:
        return node.run(f"dd if=/dev/{name} bs=512 skip={USB_DISK_PART} count=1 "
                        f"2>/dev/null | head -c {len(USB_DISK_MARK)}", timeout=60).output

    def qmp(command: str, **args) -> None:
        with Qmp(node.machine.qmp_sock) as monitor:
            monitor.execute(command, **args)

    node.machine.stop()
    start = node.machine.console_log.stat().st_size \
        if node.machine.console_log.exists() else 0
    first = gone = again = []
    mark = mark_again = parts = ""
    driver_gone = None
    devman_kept = False
    ufs_mounted = ufs_pulled = ""
    powered_off = False
    desc = None
    written = b""
    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        image = Path(tmp) / "stick.img"
        with open(image, "wb") as f:
            f.truncate(USB_DISK_MB << 20)
            mbr = bytearray(512)
            mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\0\0\0", 0x83, b"\0\0\0",
                                       USB_DISK_PART, 4096)
            mbr[510:512] = b"\x55\xaa"
            f.write(mbr)
            f.seek(USB_DISK_PART * 512)
            f.write(USB_DISK_MARK)
        try:
            # A -blockdev stays when its device goes (a -drive does not).
            node.start(extra=["-device", "qemu-xhci,id=xhci", "-blockdev",
                              f"driver=file,filename={image},node-name=stickfile",
                              "-blockdev", "driver=raw,file=stickfile,node-name=stick"])
            driver = cfg.repo / "minix" / "drivers" / "usb" / "usb_storage"
            node.run_checked("rm -rf /tmp/usbdesc")
            node.push([cfg.guest_dir / "usb" / "usb_storage_desc.c"] +
                      [driver / n for n in ("descriptors.c", "descriptors.h",
                                            "common.h", "urb_helper.h")],
                      "/tmp/usbdesc")
            desc = node.run("cd /tmp/usbdesc && cc -I. -o usb_storage_desc "
                            "usb_storage_desc.c descriptors.c && ./usb_storage_desc",
                            timeout=120)
            qmp("device_add", driver="usb-storage", id="ustick", drive="stick",
                bus="xhci.0")
            first = wait_disk(True, 30)
            if first:
                mark = read_mark(first[0])
                parts = node.run(f"ls /dev | grep '^{first[0]}'", timeout=60).output
                node.run(f"echo '{USB_DISK_WRITTEN.decode()}' | dd of=/dev/{first[0]} "
                         f"bs=512 seek={USB_DISK_WRITE} count=1 conv=sync 2>&1; sync",
                         timeout=60)
            qmp("device_del", id="ustick")
            gone = wait_disk(False, 30)
            driver_gone = node.run("ps ax | grep -c '[u]sb_storage'", timeout=60).output.strip()
            with open(image, "rb") as f:
                f.seek(USB_DISK_WRITE * 512)
                written = f.read(len(USB_DISK_WRITTEN))
            qmp("device_add", driver="usb-storage", id="ustick", drive="stick",
                bus="xhci.0")
            again = wait_disk(True, 30)
            if again:
                mark_again = read_mark(again[0])
                # UFS on the stick, and the stick goes while it is mounted:
                # the ufs service gets ENXIO. It must stay, give errors, and
                # let VFS unmount the file system.
                ufs_mounted = node.run(
                    f"newfs /dev/{again[0]}s1 >/dev/null && mkdir -p /mnt/ustick && "
                    f"mount -t ufs /dev/{again[0]}s1 /mnt/ustick && "
                    "echo data >/mnt/ustick/f && sync && echo ufs-mounted",
                    timeout=120).output
                qmp("device_del", id="ustick")
                wait_disk(False, 30)
                ufs_pulled = node.run(
                    "echo more >/mnt/ustick/g; sync; ls /mnt/ustick >/dev/null; "
                    "umount /mnt/ustick && echo ufs-unmounted", timeout=120).output
                # SIGTERM to xhci while usb_storage has the stick: xhci
                # stays until usb_storage goes. Then SIGTERM to usb_storage:
                # xhci stops, RS unbinds usb_storage while xhci stops, and
                # RS starts xhci again, which adds its devices to devman
                # again. devman must not wait for xhci, and must replace
                # the devices of the xhci that stopped.
                qmp("device_add", driver="usb-storage", id="ustick", drive="stick",
                    bus="xhci.0")
                if wait_disk(True, 30):
                    devman_pid = node.run("ps ax | awk '/[s]ervice\\/devman/{print $1}'",
                                          timeout=60).output.strip()
                    node.run("kill -TERM $(ps ax | awk '/[s]ervice\\/xhci/{print $1}'); "
                             "sleep 2; kill -TERM $(ps ax | "
                             "awk '/[s]ervice\\/usb_storage/{print $1}')", timeout=60)
                    wait_disk(False, 15)
                    restarted = wait_disk(True, 30)
                    devman_after = node.run(
                        "ps ax | awk '/[s]ervice\\/devman/{print $1}'; "
                        "cat /proc/interrupts >/dev/null; echo rs-answers",
                        timeout=60).output.split()
                    devman_kept = bool(devman_pid) and devman_pid in devman_after \
                        and "rs-answers" in devman_after and restarted == ["da0"]
            time.sleep(1)
            # With xhci, a shutdown stops a driver that has PCI functions
            # while devman has the SIGTERM of the shutdown: RS asks the PCI
            # server to release the functions, and the PCI server tells
            # devman. If the PCI server waits for devman, it waits for RS
            # (the signal manager of devman), and the shutdown stops.
            node.run("sync; (sleep 1; poweroff) >/dev/null 2>&1 &", timeout=10)
            deadline = time.monotonic() + 60
            while node.machine.running() and time.monotonic() < deadline:
                time.sleep(1)
            powered_off = not node.machine.running()
            if not powered_off:
                from . import capture as capture_mod
                log(capture_mod.capture_on_failure(
                    node, "usb: the power-off did not end") + "\n")
            with open(node.machine.console_log, "rb") as f:
                f.seek(start)
                console = f.read().decode(errors="replace")
        finally:
            node.machine.stop()
            node.start()
    log("".join(f"      {line}\n" for line in console.splitlines()
                if re.match(r"(xhci|usb|devmand|New USB|UFS|VM:|/mnt)", line)))
    log(f"      disks: {first}, after the removal: {gone}, again: {again}\n")
    log(f"      UFS on the stick: {ufs_mounted.split()}, after the removal: "
        f"{ufs_pulled.split()}\n")
    if not powered_off:
        log("".join(f"      {line}\n" for line in console.splitlines()[-40:]))
    log(f"      partition nodes: {parts.split()}\n")
    log("".join(f"      {line}\n" for line in (desc.output if desc else "").splitlines()))
    checks = [
        ("usb_storage takes the bulk endpoints of the mass storage interface "
         "only (harness/guest/usb/usb_storage_desc.c)",
         desc is not None and desc.status == 0 and "FAIL" not in desc.output),
        ("a USB stick that is added gives the disk node /dev/da0", first == ["da0"]),
        ("the disk gives the data of the stick", mark == USB_DISK_MARK.decode()),
        ("devfs reads the partition table of the stick",
         bool(first) and f"{first[0]}s1" in parts.split()),
        ("the stick gets the data that the guest writes", written == USB_DISK_WRITTEN),
        ("the disk node goes when the stick is removed", bool(first) and not gone),
        ("devmand stops usb_storage when the stick is removed", driver_gone == "0"),
        ("a stick that is added again works, as da0 again",
         again == ["da0"] and mark_again == USB_DISK_MARK.decode()),
        ("UFS on a stick that goes while it is mounted: the ufs service stays, "
         "and the unmount works",
         "ufs-mounted" in ufs_mounted and "ufs-unmounted" in ufs_pulled and
         "VM: pagefault" not in console),
        ("SIGTERM to xhci, then to usb_storage: devman and RS stay, and the "
         "xhci that RS starts again gives the stick as da0 again", devman_kept),
        ("the node powers off while xhci and usb_storage run", powered_off),
        ("no panic", "panic" not in console),
    ]
    failures = 0
    for title, ok in checks:
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
        failures += not ok
    return failures


def _guest_tool(cfg: Config, node: Node, name: str, libs: str = "") -> str:
    """Build the tool harness/guest/tools/NAME.c in the guest. Return its path.

    The guest keeps the tool and a hash of the sources: the next call builds
    the tool again only if the sources changed.
    """
    digest = hashlib.sha256(libs.encode())
    for path in sorted((cfg.guest_dir / "tools").iterdir()):
        if path.is_file():
            digest.update(path.name.encode() + b"\0" + path.read_bytes())
    stamp = f"/tmp/tools/{name}.sum"
    if node.run(f"test -x /tmp/tools/{name} && cat {stamp}", timeout=60).output.strip() \
            == digest.hexdigest():
        return f"/tmp/tools/{name}"
    node.run_checked("rm -rf /tmp/tools")
    node.push([cfg.guest_dir / "tools"], "/tmp")
    node.run_checked(f"cd /tmp/tools && cc -o {name} {name}.c {libs} && "
                     f"echo {digest.hexdigest()} > {stamp}")
    return f"/tmp/tools/{name}"


SUITES = {
    "smoke": "Check the harness and the basic tools of the guest (1 minute).",
    "threads": "Build and run the TLS and thread checks of harness/guest/threads.",
    "regress": "Build and run the regression checks of harness/guest/regress.",
    "posix": "Run the MINIX test programs in /usr/tests/minix-posix (about 30 minutes).",
    "kyua": "Run the NetBSD ATF tests with kyua in /usr/tests (hours).",
    "stress": "Run the stress checks of harness/guest/regress: races that the regress "
              "suite finds only now and then, and random calls of many threads on "
              "VFS (10 minutes, 2 CPUs or more). Not in the default suites.",
    "halt": "Halt the node some times while many processes use files, and check that it "
            "goes off without a panic (4 minutes, 2 CPUs or more).",
    "ufs": "Run the checks of the UFS tools and the UFS file server in harness/guest/ufs "
           "(amd64).",
    "zfs": "Check the ZFS service, zdb and ztest, and exchange pools with Linux (amd64).",
    "dtrace": "Run the DTrace checks of harness/guest/dtrace.",
    "bash": "Run the checks of GNU bash in harness/guest/bash.",
    "libs": "Run the checks of the libraries for LXQt in harness/guest/libs (amd64), with the ports installed.",
    "fbsdkpi": "Run the checks of the FreeBSD driver shim in harness/guest/fbsdkpi (amd64).",
    "battery": "Start the node again with an ACPI table of two batteries and an AC "
               "adapter, and check hw.acpi.battery and apm(8) (1 minute).",
    "freebsd-runtime": "Install the package freebsd-runtime (mxh build packages "
                       "--with-freebsd) with pkg, run FreeBSD programs from it, and get "
                       "the FreeBSD pkg with freebsd-pkg (needs the Internet).",
    "fbsd": "Run FreeBSD programs (harness/guest/fbsd, compiled on the host against "
            "FreeBSD 15) with the FreeBSD binary shim; downloads base.txz of FreeBSD "
            "once (amd64).",
    "xorg": "Check the graphics ports (libdrm, the X server, Mesa) on the Bochs display "
            "with the bochs KMS driver; installs .mxh/ports/ports.tgz (amd64).",
    "clock": "Boot the node under host load, and check the TSC frequency of the kernel.",
    "vmthreads": "Start VM with threads (vm_threads=4) and end processes in their page "
                 "faults on all CPUs.",
    "apic": "Check the APIC: the clock, the CPUs, the vectors, level-triggered PCI "
            "interrupts, and the VM exits of a system call.",
    "himem": "Check memory above 4 GB; needs a node with more than 4.5 GB (mxh up --memory 6144).",
    "cmake": "Cross-build harness/guest/cmake with CMake and minix/cmake, and run the "
             "programs; needs an amd64 node.",
    "curl": "Check curl with an HTTP server on the host and HTTPS in the guest "
            "(certificate verification).",
    "net": "Send bursts of Ethernet frames from the host to the e1000 driver of the "
           "private network card; start the node again with a card for each network "
           "driver that QEMU has a device for (virtio-net, rtl8139, dp8390, fxp) on "
           "QEMU user networking.",
    "audio": "Start the node again with the HD Audio controller of QEMU and check the "
             "hdaudio driver.",
    "pkg-publish": "Publish the packages of 'mxh build packages' as signed releases with test "
                   "keys, and check that pkg of the node gets them over HTTP and refuses "
                   "a changed package, a key without trust and a revoked key.",
    "pkg-install": "Start the node again with an empty second disk, and install all packages "
                   "of 'mxh build packages' into it with pkg of the node; then check, compare "
                   "with the system from the sets, and remove them.",
    "nvme": "Start the node again with an NVM Express disk and check the nvme driver "
            "(blocktest, data, MFS), then boot from NVM Express.",
    "usb": "Start the node again with an xHCI controller, a USB keyboard, mouse and tablet, "
           "and check the xhci driver (events, key repeat, hot-plug).",
    "amd64-boot": "Boot the amd64 kernel with the boot check as the first process (no node).",
    "amd64-init": "Boot amd64 with the system servers and the init check as init (no node).",
    "amd64-disk": "Boot the latest amd64 snapshot from an IDE disk to the login prompt (no node).",
    "usb-boot": "Make the USB image of the last amd64 SMP build and boot it from a USB stick "
                "with a BIOS and with UEFI (no node).",
    "netboot-install": "Make the network boot files of the last amd64 SMP build from the "
                       "packages, boot them with a BIOS, and install the system on a virtio "
                       "disk with the packages of the compiler from the web server (no node).",
    "netboot-boot": "Make the network boot files of the last amd64 SMP build and boot them "
                    "with iPXE and GRUB over HTTP, with a BIOS and with UEFI (no node).",
    "qcow2-boot": "Boot the writable disk image of the last 'mxh build qcow2 --arch amd64 --smp' "
                  "from an IDE disk, write a file, and boot again from other disks, with "
                  "UEFI, and from a USB stick beside a SATA disk with ext4 (no node).",
    "install-packages": "Make a USB image from the packages of 'mxh build packages', install it "
                        "on a virtio disk with the packages of the compiler and X11, and check "
                        "pkg on the installed system (no node).",
    "install": "Boot the USB image, install the system on an IDE, SATA, NVMe and virtio disk "
               "with minix-install, and boot from each disk (no node).",
    "packages": "Make the packages of the last amd64 SMP build, and install them in an empty "
                "directory (no node).",
    "update": "Make the disk image from the packages, and update it with minix-update to "
              "a release with new versions, then to a release with a new interface (no node).",
    "makefs": "Make UFS1 and UFS2 images larger than 2 GB with the makefs of the last amd64 "
              "SMP build (no node).",
}

# Suites that start their own QEMU and do not use a node.
HOST_SUITES = {"amd64-boot", "amd64-init", "amd64-disk", "usb-boot", "netboot-boot",
               "netboot-install",
               "qcow2-boot", "install", "install-packages", "packages", "update", "makefs"}


def _amd64_boot(cfg: Config, log) -> int:
    """Boot the amd64 kernel and read the results of the boot check."""
    # The serial console shows this text before the power-off attempt.
    done = "MINIX will now be shut down"
    console = amd64.boot(cfg, log, [amd64.bootcheck(cfg)] * len(amd64.MODULES),
                         amd64.BOOTCHECK_ARGS, done)
    failures = console.count("\nFAIL ")
    # (title, text that must be on the console, text that must not be there)
    checks = [
        ("the kernel prints its banner", "MINIX 3", None),
        ("the boot check runs to its end", "bootcheck: done, 0 failures", None),
        ("the kernel shuts down after sys_abort(RB_POWERDOWN)", done, None),
        # The power-off code must not return into the next function: the
        # declaration of poweroff_vmware_clihlt must not be __dead.
        ("the kernel halts without a fault after the power-off attempt", None,
         "pagefault in kernel"),
        ("the kernel does not panic", None, "kernel panic"),
    ]
    log("\n")
    for title, present, absent in checks:
        ok = (present is None or present in console) and (absent is None or absent not in console)
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
        failures += not ok
    return failures


def _amd64_init(cfg: Config, log) -> int:
    """Boot amd64 with the real boot modules and the init check as init."""
    done = "initcheck: done"
    console = amd64.boot(cfg, log, amd64.modules(cfg), amd64.CONSOLE_ARGS, done)
    failures = console.count("\nFAIL ")
    # (title, text that must be on the console, text that must not be there)
    checks = [
        ("the kernel prints its banner", "MINIX 3", None),
        ("VFS starts", "Started VFS", None),
        ("the init check runs to its end", "initcheck: done, 0 failures", None),
        ("the kernel does not panic", None, "kernel panic"),
        ("no process gets a page fault that VM cannot handle", None, "VM: pagefault"),
    ]
    log("\n")
    for title, present, absent in checks:
        ok = (present is None or present in console) and (absent is None or absent not in console)
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
        failures += not ok
    return failures


def _amd64_disk(cfg: Config, log) -> int:
    """Boot the latest amd64 snapshot from an IDE disk (at_wini) to the login
    prompt. A copy-on-write overlay keeps the snapshot unchanged."""
    snapshot = build.resolve(cfg, build.latest_name("amd64"))
    manifest = build.manifest(snapshot)
    done = "login:"
    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        overlay = Path(tmp) / "disk.qcow2"
        subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b",
                        str(snapshot / build.DISK_IMAGE), str(overlay)], check=True)
        console = amd64.boot(cfg, log, [snapshot / m for m in manifest["modules"]],
                             amd64.CONSOLE_ARGS, done, timeout=300,
                             boot_kernel=snapshot / manifest["boot_kernel"],
                             extra=["-drive", f"file={overlay},if=ide,format=qcow2"])
    # (title, text that must be on the console, text that must not be there)
    checks = [
        ("the root file system is mounted", "/dev/ada0s1 is mounted on /", None),
        # The bus master reads PRD table entries of 8 bytes.
        ("at_wini uses DMA", None, "bad DMA"),
        ("the system comes to the login prompt", done, None),
        ("no service panics", None, "panic"),
        ("no process gets a page fault that VM cannot handle", None, "VM: pagefault"),
        ("no program of the startup dumps core", None, "coredump signal"),
        ("minix-service accepts each kernel call of the service files", None,
         "ignoring unknown call"),
    ]
    log("\n")
    failures = 0
    for title, present, absent in checks:
        ok = (present is None or present in console) and (absent is None or absent not in console)
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
        failures += not ok
    return failures


# The GRUB menu entry of the USB image that uses the serial console
# (releasetools/x86_usbimage_grub.sh), counted from 0.
USB_SERIAL_ENTRY = 3


class _SerialQemu:
    """A QEMU process with the serial console on its standard input and output."""

    def __init__(self, cmd: list[str], qmp: Path, log):
        self.qmp = qmp
        self.log = log
        self.text = ""
        self.proc = subprocess.Popen(qemu.command(cmd), stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, stdin=subprocess.PIPE)
        os.set_blocking(self.proc.stdout.fileno(), False)

    def wait_for(self, pattern: str, timeout: float) -> bool:
        """Read the console until the text after the last write has pattern."""
        start = len(self.text)
        deadline = time.monotonic() + timeout
        while pattern not in self.text[start:]:
            if time.monotonic() > deadline or self.proc.poll() is not None:
                return False
            ready, _, _ = select.select([self.proc.stdout], [], [], 0.2)
            if ready:
                data = (self.proc.stdout.read() or b"").decode(errors="replace")
                data = data.replace("\r", "")
                self.text += data
                self.log(data)
        return True

    def type(self, line: str) -> None:
        self.proc.stdin.write(line.encode() + b"\n")
        self.proc.stdin.flush()

    def keys(self, keys: list[str]) -> None:
        """Type keys on the PS/2 keyboard. "alt-f2" is two keys together."""
        with Qmp(self.qmp) as monitor:
            for key in keys:
                monitor.execute("send-key", keys=[{"type": "qcode", "data": part}
                                                  for part in key.split("-")])
                time.sleep(0.2)

    def stop(self) -> None:
        """Stop QEMU. QEMU writes its caches of the disk images first."""
        if self.proc.poll() is None:
            try:
                with Qmp(self.qmp) as monitor:
                    monitor.execute("quit")
                self.proc.wait(10)
            except (OSError, HarnessError, subprocess.TimeoutExpired):
                pass  # QEMU does not answer, or it closed the connection
        self.cut_power()

    def cut_power(self) -> None:
        """Kill QEMU: what is only in the write cache of a disk is lost."""
        if self.proc.poll() is None:
            self.proc.kill()
        self.proc.wait()


# OVMF, the UEFI firmware of QEMU (package ovmf): the program, and the variables
# that a machine can change.
OVMF_CODE = Path("/usr/share/OVMF/OVMF_CODE_4M.fd")
OVMF_VARS = Path("/usr/share/OVMF/OVMF_VARS_4M.fd")


def _uefi_options(tmp: Path) -> list[str]:
    """The QEMU options that start a machine with UEFI. The variables are in tmp."""
    if not OVMF_CODE.is_file():
        raise HarnessError(f"no {OVMF_CODE}: install the package ovmf")
    variables = tmp / "ovmf-vars.fd"
    shutil.copy2(OVMF_VARS, variables)
    return ["-drive", f"if=pflash,format=raw,readonly=on,file={OVMF_CODE}",
            "-drive", f"if=pflash,format=raw,file={variables}"]


def _select_grub_entry(vm: _SerialQemu, entry: int) -> None:
    """Select an entry of the GRUB menu with the keyboard. The entry is counted
    from 0. The key "home" also stops the timeout."""
    vm.keys(["home"] + ["down"] * entry + ["ret"])


def _select_usb_serial(vm: _SerialQemu, uefi: bool) -> None:
    """Select the serial console in the menu of the USB image, which GRUB shows
    for 10 seconds. With UEFI, the menu is also on the serial port. With a BIOS,
    it is only on the screen: give the BIOS some seconds."""
    if uefi:
        vm.wait_for("GNU GRUB", 60)
        time.sleep(1)
    else:
        time.sleep(4)
    _select_grub_entry(vm, USB_SERIAL_ENTRY)


def _screen(qmp: Path, picture: Path) -> tuple[str, float, float]:
    """Write the screen of a machine to the PPM file picture. Return its size
    ("1280 800"), the part of its pixels that is white, and the part that is
    not black."""
    with Qmp(qmp) as monitor:
        monitor.execute("screendump", filename=str(picture))
    # A PPM file: "P6", the width and the height, the maximum, the pixels.
    _, size, _, pixels = picture.read_bytes().split(b"\n", 3)
    count = len(pixels) // 3
    black = sum(not any(pixels[i:i + 3]) for i in range(0, len(pixels), 3))
    white = pixels.count(b"\xff\xff\xff")
    return size.decode(), white / count, 1 - black / count


def _screen_text(cfg: Config, picture: Path) -> str:
    """Read the text on a PPM picture of a text console on the frame buffer: 8
    by 16 pixels for each character, in the font of the console. A cell that
    is not a character of the font gives "?"."""
    data = (cfg.repo / "etc" / "fonts" / "cp437.fnt").read_bytes()
    glyphs = {data[c * 16:c * 16 + 16]: chr(c) for c in range(255, 31, -1)}
    _, size, _, pixels = picture.read_bytes().split(b"\n", 3)
    width, height = map(int, size.split())
    # The green part of each pixel is sufficient.
    green = pixels[1::3]
    text = []
    for top in range(0, height - 15, 16):
        line = ""
        for left in range(0, width - 7, 8):
            glyph = bytes(sum(0x80 >> x for x in range(8)
                              if green[(top + y) * width + left + x])
                          for y in range(16))
            line += glyphs.get(glyph, "?")
        text.append(line.rstrip())
    return "\n".join(text)


def _report(results: dict[str, bool], log) -> int:
    """Write the results of a host suite, and return the number of failures."""
    log("\n")
    for title, ok in results.items():
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n")
    return sum(not ok for ok in results.values())


def _command(vm: _SerialQemu, line: str, timeout: float = 60) -> tuple[bool, str]:
    """Run a command on the serial console. Return its success and its output."""
    start = len(vm.text)
    # The echo of the command line does not have the text "status=0".
    vm.type(f"{line}; echo status=$?")
    return vm.wait_for("status=0", timeout), vm.text[start:]


def _check_x11(vm: _SerialQemu, picture: Path, check, log) -> None:
    """Log in on the second screen, type startx, and look for the xterm
    "login" of its xinitrc. root is logged in on the serial console. Write
    the screen to 'picture'."""
    vm.keys(["alt-f2"])
    time.sleep(2)
    vm.keys([*"root", "ret"])
    time.sleep(5)  # login(1) and the shell
    vm.keys([*"startx", "ret"])
    ok, _ = _command(vm, "n=0; until DISPLAY=:0 /usr/X11R7/bin/xwininfo -name login "
                         "2>/dev/null | grep IsViewable || [ $n -ge 60 ]; "
                         "do sleep 1; n=$((n + 1)); done; [ $n -lt 60 ]", 200)
    if not check("X starts, and shows a terminal window", ok):
        _command(vm, "tail -n 40 /var/log/Xorg.0.log")
    dimensions, white, _ = _screen(vm.qmp, picture)
    log(f"# screen: {dimensions}, white pixels: {white:.0%}\n")
    # The terminal windows are white; a text console is black.
    check("the screen shows the white windows of X", white > 0.2)


def share_boot(cfg: Config, image: Path, usb: bool, x11: bool,
               from_packages: bool = False) -> bool:
    """Boot an image for people (images.py) in QEMU, from an IDE disk or a USB
    stick, log in, and start X if the image has it. An image from packages
    must have the database of pkg and the repository of MINIX-CS, for
    minix-update. The image does not change."""
    results = cfg.state / "results"
    results.mkdir(parents=True, exist_ok=True)
    log_path = results / f"{_stamp()}-share-{image.name}.log"
    passed = True
    with open(log_path, "w") as f, tempfile.TemporaryDirectory(dir=cfg.state) as name:
        def log(text: str) -> None:
            f.write(text)
            f.flush()

        def check(title: str, ok: bool) -> bool:
            nonlocal passed
            passed = passed and ok
            line = f"{'PASS' if ok else 'FAIL'}  {title}\n"
            log(line)
            print(line, end="", flush=True)
            return ok

        tmp = Path(name)
        disk, qmp = tmp / "disk.qcow2", tmp / "qmp.sock"
        subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2",
                        "-F", "raw" if usb else "qcow2", "-b", str(image), str(disk)],
                       check=True)
        cmd = ["qemu-system-x86_64", "-machine", "pc",
               "-accel", "kvm" if kvm_available() else "tcg",
               "-cpu", "host" if kvm_available() else "max", "-m", "4096", "-smp", "4",
               "-display", "none", "-no-reboot", "-nic", "user,model=virtio-net-pci",
               "-serial", "stdio", "-qmp", f"unix:{qmp},server=on,wait=off"]
        if usb:
            cmd += ["-drive", f"if=none,id=stick,file={disk},format=qcow2",
                    "-device", "qemu-xhci",
                    "-device", "usb-storage,drive=stick,bootindex=1"]
        else:
            cmd += ["-drive", f"file={disk},if=ide,format=qcow2"]
        log(f"# {' '.join(cmd)}\n")
        vm = _SerialQemu(cmd, qmp, log)
        try:
            if usb:
                _select_usb_serial(vm, False)
            else:
                vm.wait_for("MINIX-CS amd64", 30)
                _select_grub_entry(vm, build.QCOW2_SERIAL_ENTRY)
            if check("the image boots to the login prompt", vm.wait_for("login:", 300)):
                vm.type("root")
                check("root logs in", vm.wait_for("# ", 30))
                if from_packages:
                    ok, _ = _command(vm, "pkg info -e minix-kernel minix-pkg && "
                                         "pkg -vv | grep -q '^  MINIX-CS:'", 60)
                    check("pkg knows the packages and the repository of MINIX-CS", ok)
                if x11:
                    _check_x11(vm, results / f"share-{image.stem}.ppm", check, log)
        finally:
            vm.stop()
        for word in CONSOLE_ERRORS:
            check(f"no '{word}' on the console", word not in vm.text)
    print(f"mxh: log {log_path}")
    return passed


def _usb_boot(cfg: Config, log) -> int:
    """Make the USB image of the last amd64 SMP build, and boot it in QEMU
    from a USB stick on an xHCI controller: with a BIOS (SeaBIOS), with UEFI
    (OVMF), and with UEFI from a CD. The root file system is in RAM. A disk is
    attached: the boot option disks=no must keep the system from the disks of
    the computer."""
    image = build.usb_image(cfg, arch="amd64", smp=True)
    results: dict[str, bool] = {}
    for boot, machine, uefi, media in [
            ("BIOS", "pc", False, ["qemu-xhci", "usb-storage,drive=stick,bootindex=1"]),
            ("UEFI", "q35", True, ["qemu-xhci", "usb-storage,drive=stick,bootindex=1"]),
            ("UEFI, CD", "q35", True, ["ide-cd,drive=stick,bootindex=1"])]:
        with tempfile.TemporaryDirectory(dir=cfg.state) as name:
            tmp = Path(name)
            stick, disk, qmp = tmp / "stick.qcow2", tmp / "disk.img", tmp / "qmp.sock"
            subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b",
                            str(image), str(stick)], check=True)
            subprocess.run(["qemu-img", "create", "-q", "-f", "raw", str(disk), "64M"],
                           check=True)
            cmd = ["qemu-system-x86_64", "-machine", machine,
                   "-accel", "kvm" if kvm_available() else "tcg",
                   "-cpu", "host" if kvm_available() else "max", "-m", "3072", "-smp", "2",
                   "-display", "none", "-no-reboot", "-nic", "none", "-serial", "stdio",
                   "-qmp", f"unix:{qmp},server=on,wait=off",
                   "-drive", f"if=none,id=stick,file={stick},format=qcow2",
                   *(option for device in media for option in ("-device", device)),
                   "-drive", f"file={disk},if=ide,format=raw"]
            if uefi:
                cmd += _uefi_options(tmp)
            log(f"# {' '.join(cmd)}\n")
            vm = _SerialQemu(cmd, qmp, log)
            try:
                _select_usb_serial(vm, uefi)
                results[f"{boot}: the system comes to the login prompt"] = \
                    vm.wait_for("login:", 300)
                vm.wait_for("no such text", 2)  # the messages after the prompt
                if uefi:
                    _check_uefi_system(cfg, vm, tmp / "screen.ppm", boot, results, log)
                    _check_uefi_panic(cfg, vm, tmp, boot, results, log)
            finally:
                vm.stop()
            for title, text in [
                    ("GRUB starts the kernel", "MINIX 3"),
                    ("the kernel starts the other CPU", "CPU   1 local APIC id"),
                    ("the boot ramdisk is the root file system", "Root device name is imgrd"),
                    ("no disk driver starts", "disks=no: no disk driver started.")]:
                results[f"{boot}: {title}"] = text in vm.text
            for word in CONSOLE_ERRORS:
                results[f"{boot}: no '{word}' on the console"] = word not in vm.text
    return _report(results, log)


def _netboot_boot(cfg: Config, log) -> int:
    """Make the network boot files of the last amd64 SMP build (mxh build
    netboot) with the sets of minix-base, and boot them in QEMU: iPXE from a
    USB stick, with a BIOS (ipxe.usb) and with UEFI (ipxe-efi.img). A web
    server on the host gives the files; the guest gets them at the address of
    the host in QEMU user networking (10.0.2.2). iPXE runs the boot script,
    and GRUB loads the kernel and the RAM disk over HTTP."""
    results: dict[str, bool] = {}
    with tempfile.TemporaryDirectory(dir=cfg.state) as name:
        tmp = Path(name)
        www = tmp / "www"
        requests: list[str] = []

        class Handler(netboot_serve.RangeHandler):
            def do_GET(self) -> None:
                requests.append(self.path)
                super().do_GET()

            def log_message(self, *args) -> None:
                pass

        handler = functools.partial(Handler, directory=str(www))
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            build.netboot(cfg, f"http://10.0.2.2:{server.server_address[1]}/", arch="amd64",
                          smp=True, sets="minix-base", out_dir=www)
            for boot, machine, uefi, loader in [
                    ("BIOS", "pc", False, www / "ipxe.usb"),
                    ("UEFI", "q35", True, www / "ipxe-efi.img")]:
                stick, qmp = tmp / "stick.qcow2", tmp / "qmp.sock"
                subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b",
                                str(loader), str(stick)], check=True)
                cmd = ["qemu-system-x86_64", "-machine", machine,
                       "-accel", "kvm" if kvm_available() else "tcg",
                       "-cpu", "host" if kvm_available() else "max", "-m", "3072",
                       "-smp", "2", "-display", "none", "-no-reboot", "-serial", "stdio",
                       "-qmp", f"unix:{qmp},server=on,wait=off",
                       "-netdev", "user,id=net0", "-device", "e1000,netdev=net0",
                       "-drive", f"if=none,id=stick,file={stick},format=qcow2",
                       "-device", "qemu-xhci",
                       "-device", "usb-storage,drive=stick,bootindex=1"]
                if uefi:
                    cmd += _uefi_options(tmp)
                log(f"# {' '.join(cmd)}\n")
                requests.clear()
                vm = _SerialQemu(cmd, qmp, log)
                try:
                    if uefi:
                        # GRUB for UEFI starts from the image that iPXE
                        # reads over HTTP, and shows its menu on the serial
                        # port.
                        results[f"{boot}: iPXE starts GRUB from netboot.img"] = \
                            vm.wait_for("GNU GRUB", 300)
                        time.sleep(1)
                    else:
                        # GRUB shows its menu after it got grub.cfg, only on
                        # the screen.
                        deadline = time.time() + 180
                        while "/grub.cfg" not in requests and time.time() < deadline:
                            time.sleep(1)
                        results[f"{boot}: iPXE starts GRUB, and GRUB gets grub.cfg"] = \
                            "/grub.cfg" in requests
                        # GRUB then reads the files of the menu entries; the
                        # menu comes after that. A key before it is lost.
                        deadline = time.time() + 60
                        while _screen(vm.qmp, tmp / "screen.ppm")[2] < 0.02 and \
                                time.time() < deadline:
                            time.sleep(1)
                        time.sleep(1)
                    _select_grub_entry(vm, USB_SERIAL_ENTRY)
                    results[f"{boot}: the system comes to the login prompt"] = \
                        vm.wait_for("login:", 600)
                    vm.wait_for("no such text", 2)
                    log(f"\n# {boot}: requests: {' '.join(sorted(set(requests)))}\n")
                    if not results[f"{boot}: the system comes to the login prompt"]:
                        _screen(vm.qmp, tmp / "screen.ppm")
                        log(f"\n# screen:\n{_screen_text(cfg, tmp / 'screen.ppm')}\n")
                finally:
                    vm.stop()
                    stick.unlink(missing_ok=True)
                for title, text in [
                        ("GRUB starts the kernel", "MINIX 3"),
                        ("the boot ramdisk is the root file system",
                         "Root device name is imgrd")]:
                    results[f"{boot}: {title}"] = text in vm.text
                for word in CONSOLE_ERRORS:
                    results[f"{boot}: no '{word}' on the console"] = word not in vm.text
        finally:
            server.shutdown()
    return _report(results, log)


def _netboot_install(cfg: Config, log) -> int:
    """Make the network boot files of the last amd64 SMP build from the
    packages (mxh build netboot --from-packages) with the packages of
    minix-base, and boot them with a BIOS as _netboot_boot() does.
    minix-install must get the file SETS and the packages of the compiler
    from the web server, and install them with pkg on a virtio disk."""
    results: dict[str, bool] = {}
    with tempfile.TemporaryDirectory(dir=cfg.state) as name:
        tmp = Path(name)
        www = tmp / "www"
        requests: list[str] = []

        class Handler(netboot_serve.RangeHandler):
            def do_GET(self) -> None:
                requests.append(self.path)
                super().do_GET()

            def log_message(self, *args) -> None:
                pass

        handler = functools.partial(Handler, directory=str(www))
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            build.netboot(cfg, f"http://10.0.2.2:{server.server_address[1]}/", arch="amd64",
                          smp=True, sets="minix-base", out_dir=www, from_packages=True)
            stick, qmp, target = tmp / "stick.qcow2", tmp / "qmp.sock", tmp / "target.qcow2"
            subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b",
                            str(www / "ipxe.usb"), str(stick)], check=True)
            subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", str(target), "16G"],
                           check=True)
            cmd = ["qemu-system-x86_64", "-machine", "pc",
                   "-accel", "kvm" if kvm_available() else "tcg",
                   "-cpu", "host" if kvm_available() else "max", "-m", "3072",
                   "-smp", "2", "-display", "none", "-no-reboot", "-serial", "stdio",
                   "-qmp", f"unix:{qmp},server=on,wait=off",
                   "-netdev", "user,id=net0", "-device", "e1000,netdev=net0",
                   "-drive", f"if=none,id=stick,file={stick},format=qcow2",
                   "-device", "qemu-xhci",
                   "-device", "usb-storage,drive=stick,bootindex=1",
                   "-drive", f"if=none,id=target,file={target},format=qcow2",
                   "-device", "virtio-blk-pci,drive=target,disable-legacy=on"]
            log(f"# {' '.join(cmd)}\n")
            vm = _SerialQemu(cmd, qmp, log)
            try:
                deadline = time.time() + 180
                while "/grub.cfg" not in requests and time.time() < deadline:
                    time.sleep(1)
                deadline = time.time() + 60
                while _screen(vm.qmp, tmp / "screen.ppm")[2] < 0.02 and \
                        time.time() < deadline:
                    time.sleep(1)
                time.sleep(1)
                _select_grub_entry(vm, USB_SERIAL_ENTRY)
                results["the system comes to the login prompt"] = vm.wait_for("login:", 600)
                if results["the system comes to the login prompt"]:
                    vm.type("root")
                    vm.wait_for("# ", 30)
                    ok, text = _command(vm, "sysenv packages")
                    results["the boot option packages= gives the repository"] = \
                        ok and "/packages" in text
                    ok, _ = _command(vm, "minix-install -y -s minix-comp -H mxhtest "
                                         "-z UTC vtbd0", 1800)
                    results["minix-install installs the system with the packages"] = ok
                    if not ok:
                        _command(vm, "tail -n 30 /tmp/minix-install.log")
                    ok, _ = _command(vm, "mount /dev/vtbd0s2 /mnt && "
                                         "pkg -r /mnt info -e minix-clang && "
                                         "test -x /mnt/usr/bin/clang", 60)
                    results["pkg of the installed system knows the packages of the "
                            "compiler"] = ok
                    _command(vm, "umount /mnt")
                results["minix-install gets SETS and packages over HTTP"] = \
                    "/packages/SETS" in requests and \
                    any(r.startswith("/packages/minix-clang-") for r in requests)
            finally:
                vm.stop()
            for word in CONSOLE_ERRORS:
                results[f"no '{word}' on the console"] = word not in vm.text
        finally:
            server.shutdown()
    return _report(results, log)


def _check_uefi_system(cfg: Config, vm: _SerialQemu, picture: Path, boot: str,
                       results: dict[str, bool], log) -> None:
    """Check the parts of a system that are different with UEFI: the clock,
    which has no BIOS that tells the type of the computer, and the screen,
    which has no text mode. The serial console has the login prompt."""
    vm.type("root")
    vm.wait_for("# ", 30)
    vm.type("date -u +now=%s=")
    vm.wait_for("now=", 30)
    vm.wait_for("no such text", 1)
    clock = re.search(r"now=(\d+)=", vm.text)
    results[f"{boot}: the clock has the time of the computer"] = \
        clock is not None and abs(int(clock[1]) - time.time()) < 60
    # The second screen has a login prompt, and shows the characters that a
    # person types.
    vm.keys(["alt-f2"])
    time.sleep(2)
    vm.keys([*"root", "ret"])
    time.sleep(5)
    _screen(vm.qmp, picture)
    text = _screen_text(cfg, picture)
    log(f"\n# screen:\n{text}\n")
    results[f"{boot}: the screen shows a login on the second console"] = \
        "login: root" in text and "# " in text


def _write_kernel(vm: _SerialQemu, tmp: Path, address: int, data: bytes) -> None:
    """Write to the memory of the kernel, through the GDB server of QEMU."""
    path = tmp / "gdb.sock"
    with Qmp(vm.qmp) as monitor:
        monitor.execute("human-monitor-command", **{
            "command-line": f"gdbserver unix:{path},server=on,wait=off"})
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as gdb:
        gdb.settimeout(10)
        gdb.connect(str(path))
        # The connection stops the machine, and "D" (detach) starts it again.
        for packet in (f"M{address:x},{len(data):x}:{data.hex()}", "D"):
            gdb.sendall(f"${packet}#{sum(packet.encode()) % 256:02x}".encode())
            reply = b""
            while b"#" not in reply:
                part = gdb.recv(256)
                if not part:
                    raise HarnessError("the GDB server of QEMU closed the connection")
                reply += part
            gdb.sendall(b"+")
            if b"$OK#" not in reply:
                raise HarnessError(f"the GDB server of QEMU answers {reply!r} to {packet}")


def _check_uefi_panic(cfg: Config, vm: _SerialQemu, tmp: Path, boot: str,
                      results: dict[str, bool], log) -> None:
    """Make the kernel panic, and read the message on the screen. A computer
    with UEFI has no text mode, thus the kernel must draw the message. An
    instruction that is not valid, in a function that only the first CPU
    calls at each clock tick, causes the panic."""
    kernel = cfg.state / "builds" / f"latest{build.flavor('amd64', True)}" / "kernel"
    symbols = subprocess.run(["nm", str(kernel)], check=True, capture_output=True, text=True)
    address = re.search(r"^([0-9a-f]+) \w clock_advance$", symbols.stdout, re.M)
    if address is None:
        raise HarnessError(f"{kernel} has no function clock_advance")
    _write_kernel(vm, tmp, int(address[1], 16), b"\x0f\x0b")  # ud2
    time.sleep(5)
    _screen(vm.qmp, tmp / "panic.ppm")
    text = _screen_text(cfg, tmp / "panic.ppm")
    log(f"\n# screen after the panic:\n{text}\n")
    for title, words in [
            ("the title", "Minix panic. System diagnostics buffer:"),
            ("the cause", "kernel panic: "),
            ("the stack trace", "kernel on CPU 0: 0x"),
            ("how to reboot", "System has panicked. To reboot")]:
        results[f"{boot}: a kernel panic shows {title} on the screen"] = words in text


def _check_cd_drive(vm: _SerialQemu, disc: Path, results: dict[str, bool]) -> None:
    """Check the CD drive that QEMU adds to a machine (ada2 of at_wini). An empty
    drive is not a disk: at_wini gets the size from the drive, and does not
    make one up. After a person inserts a disc, the disk has the size of it."""
    size = 3 * 2048 * 512
    vm.type("lsblk -d -n -o NAME; echo lsblk-$?")
    start = len(vm.text)
    results["ide: lsblk does not show an empty CD drive"] = \
        vm.wait_for("lsblk-0", 30) and re.search(r"^ada2", vm.text[start:], re.M) is None
    disc.write_bytes(b"MINIX-CS".ljust(size, b"\0"))
    with Qmp(vm.qmp) as monitor:
        monitor.execute("blockdev-change-medium", device="ide1-cd0", filename=str(disc),
                        format="raw")
    # The first lookup of the name makes devfs probe the drive again.
    start = len(vm.text)
    vm.type("test -b /dev/ada2; lsblk -n -b -o SIZE /dev/ada2; "
            "dd if=/dev/ada2 bs=2048 count=1 | head -c 8; echo; echo cd-$?")
    vm.wait_for("cd-0", 60)
    results["ide: lsblk shows the size of a CD"] = str(size) in vm.text[start:]
    results["ide: the CD can be read"] = "MINIX-CS" in vm.text[start:]


def _ext4_disk(path: Path) -> None:
    """Make a disk image with an MBR and one ext4 partition: the internal disk
    of a computer, with a different system."""
    subprocess.run(["truncate", "-s", "256M", str(path)], check=True)
    subprocess.run(["sfdisk", "-q", str(path)], input=b"label: dos\nstart=2048, type=83\n",
                   check=True)
    subprocess.run(["mkfs.ext4", "-q", "-F", "-E", "offset=1048576", str(path), "200M"],
                   check=True)


def _qcow2_boot(cfg: Config, log) -> int:
    """Boot the writable disk image (mxh build qcow2) in QEMU with SeaBIOS and
    GRUB: from an IDE disk (at_wini), a virtio disk (virtio_blk) and a SATA
    disk (ahci; QEMU gives no PCS interrupt for the disk). The IDE computer
    has 4 GB: memory above 4 GB is then in use, and at_wini cannot use DMA
    for buffers there. It moves the data with sys_safe_insw(), into buffer
    pages that are not in memory yet. Then boot it with
    UEFI (OVMF) from a virtio disk and an NVMe disk. In the first boot, write
    a file; in the other boots, the file must be there.

    The last boot is from a USB stick on a computer whose SATA disk (c0d0 of
    the boot RAM disk) has an ext4 file system: the RAM disk must find the
    root file system on the stick by the disk signature of its MBR (boot
    option rootdisksig), not take c0d0."""
    image = cfg.state / "qcow2" / f"minix-cs{build.flavor('amd64', True)}.qcow2"
    if not image.is_file():
        raise HarnessError(f"no {image}: run 'mxh build qcow2 --arch amd64 --smp' first")
    token = f"qcow2-{secrets.token_hex(4)}"
    results: dict[str, bool] = {}
    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        disk = Path(tmp) / "disk.qcow2"
        ext4 = Path(tmp) / "ext4.img"
        qmp = Path(tmp) / "qmp.sock"
        subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "qcow2", "-b",
                        str(image), str(disk)], check=True)
        _ext4_disk(ext4)
        size = int(json.loads(subprocess.run(
            ["qemu-img", "info", "--output=json", str(disk)], check=True,
            capture_output=True, text=True).stdout)["virtual-size"])
        for boot, root, machine, drive in [
                ("ide", "ada0s1", "pc", ["-drive", f"file={disk},if=ide,format=qcow2"]),
                ("virtio", "vtbd0s1", "pc", ["-drive", f"file={disk},if=none,id=d0,format=qcow2",
                                  "-device", "virtio-blk-pci,drive=d0,disable-legacy=on"]),
                ("sata", "ada0s1", "q35", ["-drive", f"file={disk},if=ide,format=qcow2"]),
                ("uefi-virtio", "vtbd0s1", "q35", ["-drive", f"file={disk},if=none,id=d0,format=qcow2",
                                        "-device", "virtio-blk-pci,drive=d0"]),
                ("uefi-nvme", "nda0s1", "q35", ["-drive", f"file={disk},if=none,id=d0,format=qcow2",
                                      "-device", "nvme,drive=d0,serial=d0"]),
                ("usb-with-sata", "da0s1", "q35",
                 ["-drive", f"file={ext4},if=none,id=sata,format=raw",
                  "-device", "ide-hd,drive=sata,bus=ide.0,bootindex=1",
                  "-device", "qemu-xhci,id=xhci",
                  "-drive", f"file={disk},if=none,id=stick,format=qcow2",
                  "-device", "usb-storage,drive=stick,bus=xhci.0,bootindex=0"])]:
            cmd = ["qemu-system-x86_64", "-machine", machine,
                   "-accel", "kvm" if kvm_available() else "tcg",
                   "-cpu", "host" if kvm_available() else "max",
                   "-m", "4096" if boot == "ide" else "2048", "-smp", "2",
                   "-display", "none", "-no-reboot", "-nic", "none", "-serial", "stdio",
                   "-qmp", f"unix:{qmp},server=on,wait=off", *drive]
            if boot.startswith("uefi"):
                cmd += _uefi_options(Path(tmp))
            log(f"# {' '.join(cmd)}\n")
            vm = _SerialQemu(cmd, qmp, log)
            try:
                results[f"{boot}: GRUB shows its menu"] = vm.wait_for("MINIX-CS amd64", 30)
                _select_grub_entry(vm, build.QCOW2_SERIAL_ENTRY)
                results[f"{boot}: the root file system is mounted"] = \
                    vm.wait_for(f"/dev/{root} is mounted on /", 120)
                results[f"{boot}: the system comes to the login prompt"] = \
                    vm.wait_for("login:", 180)
                vm.type("root")
                results[f"{boot}: root logs in"] = vm.wait_for("# ", 30)
                if boot == "ide":
                    vm.type(f"echo {token} > /root/persist; sync; echo wrote-$?")
                    results["ide: a file is written"] = vm.wait_for("wrote-0", 30)
                else:
                    vm.type("cat /root/persist")
                    results[f"{boot}: the file of the first boot is there"] = \
                        vm.wait_for(token, 30)
                if boot == "virtio":
                    # An image from packages (--from-packages) has the
                    # database of pkg: it must know the packages, and the
                    # files must be as the packages installed them. printf:
                    # the echo of the command does not have the answers, and
                    # "-end" comes after the complete answer.
                    start = len(vm.text)
                    vm.type("if [ ! -f /var/db/pkg/local.sqlite ]; then a=no-database; "
                            "elif pkg check -q -s -a; then "
                            "a=ok-`pkg query -a %n | wc -l | tr -d ' '`; "
                            "else a=changed; fi; printf 'pkg-%s-%s\\n' $a end")
                    vm.wait_for("-end", 600)
                    answer = vm.text[start:]
                    results[f"{boot}: pkg finds no changed file (image from packages)"] = \
                        "pkg-ok-" in answer or "pkg-no-database" in answer
                vm.type("lsblk -l -n -o NAME,TYPE,FSTYPE,MOUNTPOINT; echo lsblk-$?")
                results[f"{boot}: lsblk shows the EFI system partition"] = \
                    vm.wait_for("vfat", 30) and vm.wait_for("lsblk-0", 10)
                if boot == "usb-with-sata":
                    # The stick has more than 4 GiB: its size must not be
                    # cut to 32 bits (usb_storage).
                    vm.type("lsblk -b -d -n -o SIZE /dev/da0; echo size-$?")
                    results[f"{boot}: the stick has its full size ({size} bytes)"] = \
                        vm.wait_for(f"{size}\nsize-0", 30)
                    vm.type("lsblk -l -n -o NAME,MOUNTPOINT | awk '$2 == \"/usr\" || "
                            "$2 == \"/home\" { printf \"on-%s \", $1 } END { print \"\" }'")
                    results[f"{boot}: /usr and /home are on the stick"] = \
                        vm.wait_for("on-da0s2 on-da0s3", 30)
                    vm.type("lsblk -l -n -o NAME | grep -c '^ada0s1$'; echo sata-$?")
                    results[f"{boot}: the system also starts the driver of the SATA disk"] = \
                        vm.wait_for("1\nsata-0", 30)
                if boot == "ide":
                    _check_cd_drive(vm, Path(tmp) / "cd.img", results)
                # A sync before the stop: QEMU stops without the shutdown.
                vm.type("sync; shutdown -h now")
                vm.wait_for("MINIX will now be shut down", 30)
            finally:
                vm.stop()
            for word in CONSOLE_ERRORS:
                results[f"{boot}: no '{word}' on the console"] = word not in vm.text
            # All drivers get SIGTERM at the shutdown, before the unmount. A
            # disk driver must stay until its last device is closed, so that
            # the file servers can write their data.
            results[f"{boot}: no disk write error at the shutdown"] = \
                re.search(r": write at offset \d+, length \d+: error", vm.text) is None
    return _report(results, log)


# The disks of the install suite: the machine type of QEMU, the options that
# add the disk "target", its name in devfs, its size in GB, and the firmware of
# the installation, of the first boot and of the second boot. The IDE disk is
# the first drive of the second channel (drive 2 of at_wini): devfs must probe
# the drives of both channels. An installed disk must start with a BIOS and with
# UEFI: the NVMe disk starts with both.
#
# The computer of the NVMe disk also has an empty NVMe disk on the controller
# before it. The boot RAM disk starts only the driver of the disk that has the
# root file system; the system must start the other one.
INSTALL_DISKS = {
    "ide": ("pc", ["-device", "ide-hd,drive=target,bus=ide.1"], "ada2", 40,
            ("BIOS", "BIOS", "BIOS")),
    "ahci": ("q35", ["-device", "ide-hd,drive=target,bus=ide.0"], "ada0", 40,
             ("UEFI", "UEFI", "UEFI")),
    # A small disk has no partition for /home.
    "nvme": ("q35", ["-drive", "if=none,id=other,file={tmp}/other.qcow2,format=qcow2",
                     "-device", "nvme,drive=other,serial=other",
                     "-device", "nvme,drive=target,serial=target,bootindex=2"], "nda1", 8,
             ("BIOS", "BIOS", "UEFI")),
    "virtio": ("pc", ["-device", "virtio-blk-pci,drive=target,disable-legacy=on"],
               "vtbd0", 40, ("BIOS", "BIOS", "BIOS")),
    # / and /home are datasets of a ZFS pool (minix-install -f zfs).
    "zfs": ("pc", ["-device", "virtio-blk-pci,drive=target,disable-legacy=on"],
            "vtbd0", 8, ("BIOS", "BIOS", "BIOS")),
    # The same with UEFI: GRUB on the EFI system partition, the pool on NVMe.
    "zfs-uefi": ("q35", ["-device", "nvme,drive=target,serial=target"], "nda0", 8,
                 ("UEFI", "UEFI", "UEFI")),
}
# The type of / of the disks of INSTALL_DISKS that do not have UFS.
INSTALL_FSTYPES = {"zfs": "zfs", "zfs-uefi": "zfs"}
# The words that must not be on the console.
CONSOLE_ERRORS = ["panic", "VM: pagefault", "coredump signal"]


def _install_packages(cfg: Config, log) -> int:
    """Install a system from packages: as the install suite on the virtio disk,
    with a USB image from packages (mxh build usb --from-packages).
    minix-install adds the packages of the compiler and of X11 with pkg, and
    pkg of the installed system must know all packages."""
    image = build.usb_image(cfg, arch="amd64", smp=True, sets="minix-base",
                            from_packages=True)
    sets = {line.split()[0]: line.split()[2:] for line in
            (build.obj_dir(cfg, "amd64", True) / "usb" / "packages" / "SETS")
            .read_text().splitlines()}
    x11 = "xserver" in sets
    # The sets that minix-install adds with -y: the compiler and X11.
    added = ["minix-comp"] + (["xbase", "xetc", "xfont", "xserver"] if x11 else [])
    packages = sorted({name for set_name in added for name in sets[set_name]})
    results: dict[str, bool] = {}
    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        updates = _update_catalogues(cfg, Path(tmp))
        _install_on("virtio", image, Path(tmp), results, x11, log, packages=packages,
                    updates=updates)
    return _report(results, log)


def _update_catalogues(cfg: Config, tmp: Path) -> tuple[Path, str]:
    """Make an ISO image with two signed catalogues of the packages of the last
    amd64 SMP build, for minix-update on the installed system: amd64/good is
    signed with a test key, amd64/other with a second test key. Return the
    image and the fingerprint file of the first key."""
    repo = packages.repository(cfg, "amd64", True)
    www, iso = tmp / "www", tmp / "catalogues"
    keys = tmp / "keys"
    good = packages.make_key(cfg, keys / "good.key")
    packages.make_key(cfg, keys / "other.key")
    for name in ("good", "other"):
        release = packages.publish(cfg, repo, www, "amd64", keys / f"{name}.key", name)
        # minix-update -n needs only the catalogue, not the packages.
        (iso / "amd64" / name).mkdir(parents=True)
        for path in release.iterdir():
            if path.name in packages.CATALOGUE or path.suffix != ".pkg":
                shutil.copy2(path, iso / "amd64" / name / path.name)
        shutil.rmtree(release)
    image = tmp / "catalogues.iso"
    subprocess.run(["xorriso", "-as", "mkisofs", "-quiet", "-R", "-o", str(image),
                    str(iso)], check=True)
    return image, packages.fingerprint(good)


def _check_updates(vm: "_SerialQemu", fingerprint: str, check) -> None:
    """minix-update on the installed system, with the catalogues of
    _update_catalogues() on a second disk in place of the repository of
    MINIX-CS: the system trusts the first test key."""
    # The terminal takes lines of at most 255 characters: short commands.
    ok, _ = _command(vm, "set -- $(lsblk -l -n -o NAME,FSTYPE | grep ' iso9660$') && "
                         "mkdir -p /mnt/updates && mount -r -t isofs /dev/$1 /mnt/updates")
    trusted = "/usr/share/keys/pkg/trusted/test"
    for i, line in enumerate(fingerprint.splitlines()):
        ok = _command(vm, f"echo '{line}' {'>' if i == 0 else '>>'}{trusted}")[0] and ok
    ok = _command(vm, "cp /etc/pkg/MINIX-CS.conf /tmp/MINIX-CS.conf")[0] and ok
    if not check("the disk with the test catalogues is mounted", ok):
        return
    url = "file:///mnt/updates/amd64"
    ok, text = _command(vm, f"sed 's|url: .*|url: \"{url}/good\",|' /tmp/MINIX-CS.conf "
                            ">/etc/pkg/MINIX-CS.conf && minix-update -n", 300)
    check("minix-update -n accepts the catalogue of a trusted key", ok)
    ok, _ = _command(vm, f"sed 's|url: .*|url: \"{url}/other\",|' /tmp/MINIX-CS.conf "
                         ">/etc/pkg/MINIX-CS.conf && rm -rf /var/db/pkg/repos && "
                         "! minix-update -n", 300)
    check("minix-update refuses the catalogue of a key without trust", ok)
    _command(vm, "cp /tmp/MINIX-CS.conf /etc/pkg/MINIX-CS.conf && "
                 "rm /usr/share/keys/pkg/trusted/test && umount /mnt/updates")


def _install(cfg: Config, log) -> int:
    """Install the system of the USB image on virtual disks, and boot them.

    For each disk of INSTALL_DISKS: boot the USB image from a USB stick, run
    minix-install, then boot two times without the stick. The first boot
    writes files to / and /home; the second boot must find them."""
    # Without the compiler: minix-install adds it from the USB stick.
    image = build.usb_image(cfg, arch="amd64", smp=True, sets="minix-base")
    x11 = (build.obj_dir(cfg, "amd64", True) / "usb" / "sets" / "xserver.tgz").is_file()
    if not x11:
        log("SKIP  X11 on the installed system: the last build was made without --x11\n")
    results: dict[str, bool] = {}
    for name in INSTALL_DISKS:
        log(f"\n# install on {name}\n")
        with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
            _install_on(name, image, Path(tmp), results, x11, log)
    return _report(results, log)


def _packages(cfg: Config, log) -> int:
    """Make the packages of the last amd64 SMP build, and install them in an
    empty directory with pkg."""
    packages.make(cfg, "amd64", True)
    missing = packages.missing_libraries(cfg, "amd64", True, "minix-curl")
    different = packages.compare_with_sets(cfg, "amd64", True)
    _, sets = packages.last_build(cfg, "amd64", True)
    # Clang 13 gives the names of lambda functions the path of their file, also
    # with -ffile-prefix-map. The programs of LLVM have such names.
    paths = [f for f in packages.files_with_path(sets, cfg.repo)
             if f not in ("usr/bin/clang", "usr/bin/llvm-symbolizer")]
    mix = packages.interface_mix(cfg, "amd64", True)
    mix.update(_prebuilt_checks(cfg))
    record, sets = packages.last_build(cfg, "amd64", True)
    mix["a build without X11 has no X11 sets"] = record["x11"] or \
        not [p for p in sets if p.name.startswith("x")]
    mix.update(_port_packages(cfg, log))
    for line in missing + different[:50] + paths:
        log(f"  {line}\n")
    return _report({
        "a package brings the packages of its shared libraries": not missing,
        "the system from packages is equal to the system from sets": not different,
        "no file contains the path of the checkout": not paths, **mix}, log)


# The checks of the freebsd-runtime suite: (title, command). The commands run
# in this order on the node, after "pkg add" of the package.
FREEBSD_RUNTIME_CHECKS = [
    ("/compat/freebsd is a link to /usr/compat/freebsd",
     "test \"$(readlink /compat/freebsd)\" = /usr/compat/freebsd"),
    ("the users of MINIX are in the user database of /compat/freebsd",
     "test -f /compat/freebsd/etc/pwd.db && "
     "/compat/freebsd/usr/bin/id -un root | grep -x root"),
    ("ldconfig made the hints file of ld-elf.so.1",
     "test -s /compat/freebsd/var/run/ld-elf.so.hints"),
    ("FreeBSD programs of the package run: sh, ls, awk",
     "/compat/freebsd/bin/sh -c 'echo ok' | grep -x ok && "
     "/compat/freebsd/bin/ls /compat/freebsd/usr/local/sbin >/dev/null && "
     "echo 1 2 | /compat/freebsd/usr/bin/awk '{print $1 + $2}' | grep -x 3"),
    ("pkg check finds no changed file of the package",
     "pkg check -s freebsd-runtime"),
    ("freebsd-pkg gets pkg from pkg.FreeBSD.org (signature checked) and runs it",
     "freebsd-pkg -v && test -x /compat/freebsd/usr/local/sbin/pkg-static"),
    ("freebsd-pkg installs a FreeBSD package (jq) from pkg.FreeBSD.org, and it runs",
     "freebsd-pkg install -y jq && echo '{\"a\": [1, 2]}' | "
     "/compat/freebsd/usr/local/bin/jq -c '.a | add' | grep -x 3"),
    ("freebsd-pkg runs the triggers of a package: shared-mime-info builds mime.cache",
     "freebsd-pkg install -y shared-mime-info && "
     "test -s /compat/freebsd/usr/local/share/mime/mime.cache && "
     "test -z \"$(ls /compat/freebsd/usr/local/var/db/pkg/triggers)\""),
]


def _freebsd_runtime(cfg: Config, node: Node, log) -> int:
    """Install the package freebsd-runtime of the repository of the last amd64
    SMP build on the node with pkg, then run FREEBSD_RUNTIME_CHECKS."""
    repo = packages.repository(cfg, "amd64", True)
    found = sorted(repo.glob(f"{packages.FREEBSD_RUNTIME}-*.pkg"))
    if not found:
        log("SKIP  no package freebsd-runtime: run 'mxh build packages --arch amd64 "
            "--smp --with-freebsd'\n")
        return 1
    node.run("pkg delete -y freebsd-runtime >/dev/null 2>&1; "
             "rm -rf /usr/compat/freebsd /compat")
    node.push([found[-1]], "/usr/tmp")
    result = node.run(f"pkg add /usr/tmp/{found[-1].name} && rm /usr/tmp/{found[-1].name}",
                      timeout=900)
    failures = not result.ok
    log(f"{'PASS' if result.ok else 'FAIL'}  pkg add installs freebsd-runtime\n"
        f"{result.output}\n")
    if not result.ok:
        return failures
    for title, command in FREEBSD_RUNTIME_CHECKS:
        result = node.run(command, timeout=900)
        failures += not result.ok
        log(f"{'PASS' if result.ok else 'FAIL'}  {title}\n{result.output}\n")
    result = node.run("pkg delete -y freebsd-runtime && test ! -e /compat/freebsd/bin/sh",
                      timeout=900)
    failures += not result.ok
    log(f"{'PASS' if result.ok else 'FAIL'}  pkg delete removes the files of the package\n"
        f"{result.output}\n")
    return failures


def _port_packages(cfg: Config, log) -> dict[str, bool]:
    """Make the packages of the last build with the ports in a different
    repository, and install them in an empty directory. Nothing if no port
    is built."""
    dest = ports.work_dir(cfg) / "dest"
    missing = [name for name in ports.all_names(cfg)
               if not (dest / name / ".mxh-port").is_file()]
    if missing:
        log(f"SKIP  packages of the ports: {' '.join(missing)} not built: run "
            "'mxh build ports --arch amd64 --smp'\n")
        return {}
    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        repo = packages.make(cfg, "amd64", True, repo=Path(tmp) / "repo", with_ports=True)
        names = packages.all_packages(repo)
        different = packages.compare_with_sets(cfg, "amd64", True, with_ports=True, repo=repo)
    for line in different[:50]:
        log(f"  {line}\n")
    return {"each port is a package": all(p in names for p in ports.all_names(cfg)),
            "the system from packages with the ports is equal to the sets with the "
            "files of the ports": not different}


def _prebuilt_checks(cfg: Config) -> dict[str, bool]:
    """Check how 'mxh build --prebuilt' selects a release and decides if a
    full build is necessary. Two test releases: an older one of HEAD, and a
    newer one of a commit that is not in the history."""
    repo = packages.repository(cfg, "amd64", True)
    head = build.git(cfg, "rev-parse", "HEAD")
    results = {}
    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        tmp = Path(tmp)
        key = tmp / "test.key"
        packages.make_key(cfg, key)
        www = tmp / "www"
        for name, revision in (("20000101-000000", head), ("20000102-000000", "1" * 40)):
            release = packages.publish(cfg, repo, www, "amd64", key, name)
            (release / build.RECORD).write_text(json.dumps(
                {"revision": revision, "x11": True, "dirty": False}) + "\n")
        url, record = prebuilt.find_release(cfg, str(www), "amd64", True, True)
        results["--prebuilt takes the newest release whose commit is in the history"] = \
            url.endswith("/20000101-000000") and record["revision"] == head
        try:
            prebuilt.find_release(cfg, str(www), "amd64", True, False)
            refused = False
        except HarnessError:
            refused = True
        results["--prebuilt takes no release of a build with other options"] = refused
    results["--prebuilt builds only the services after a change of their C files"] = \
        prebuilt.reason_for(["minix/servers/vfs/open.c", "docs/packaging.md",
                             "distrib/packages/base.rules"]) is None
    results["--prebuilt makes a full build after a change of a header or a library"] = \
        all(prebuilt.reason_for([path]) for path in
            ("minix/servers/vfs/proto.h", "lib/libc/gen/err.c", "minix/servers/vfs/Makefile"))
    return results


# More than 2 GB: a byte offset of the last sectors does not fit in 32 bits.
MAKEFS_FILE_MB = 2300


def _status(vm: _SerialQemu, line: str, timeout: float) -> tuple[int | None, str]:
    """Run a command on the serial console. Return its exit status (None if
    it did not end) and its output. The echo of the command line does not have
    "-end": printf writes it after the status."""
    start = len(vm.text)
    vm.type(f"{line}; printf 'rc-%s-%s\\n' $? end")
    vm.wait_for("-end", timeout)
    match = re.search(r"rc-(\d+)-end", vm.text[start:])
    return (int(match.group(1)) if match else None), vm.text[start:]


def _update(cfg: Config, log) -> int:
    """Update a system from packages with minix-update.

    Make the disk image from the packages of the last build (release 1).
    Make release 2: the same files with new versions of all packages. Make
    release 3: release 2 with the next interface number. A Python HTTP server
    on the host gives the releases. Boot the image: minix-update must update
    the system to release 2, put the new kernel in /boot/minix_default, and
    the system must start again with the packages of release 2. Then with
    release 3, minix-update must only download the packages. At the next
    start, /etc/rc installs them and starts the computer again, and the
    system then has release 3."""
    arch, smp = "amd64", True
    repo = packages.repository(cfg, arch, smp)
    image = build.qcow2_image(cfg, arch=arch, smp=smp, image_only=True, from_packages=True)
    number = packages.read_interface(cfg)[0]
    results: dict[str, bool] = {}
    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        tmp = Path(tmp)
        www = tmp / "www"
        shutil.copytree(repo, www / "r2")
        packages.make(cfg, arch, smp, repo=www / "r2", renew=True)
        shutil.copytree(www / "r2", www / "r3")
        packages.make(cfg, arch, smp, repo=www / "r3", renew=True, number=number + 1)
        index = json.loads((www / "r2" / packages.INDEX).read_text())
        index3 = json.loads((www / "r3" / packages.INDEX).read_text())
        kernel2 = index["minix-kernel"]["version"]

        def versions(out: str) -> dict[str, str]:
            return dict(re.findall(r"^(minix-[a-z0-9-]+)=(\S+)\r?$", out, re.M))

        def versions_of(release: dict) -> dict[str, str]:
            return {name: package["version"] for name, package in release.items()}

        handler = functools.partial(_QuietHTTPHandler, directory=str(www))
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        url = f"http://{HOST_FROM_GUEST}:{server.server_address[1]}"
        disk, qmp = tmp / "disk.qcow2", tmp / "qmp.sock"
        subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "qcow2", "-b",
                        str(image), str(disk)], check=True)
        cmd = ["qemu-system-x86_64", "-machine", "pc",
               "-accel", "kvm" if kvm_available() else "tcg",
               "-cpu", "host" if kvm_available() else "max", "-m", "2048", "-smp", "2",
               "-display", "none", "-no-reboot", "-nic", "user,model=e1000",
               "-serial", "stdio", "-qmp", f"unix:{qmp},server=on,wait=off",
               "-drive", f"file={disk},if=none,id=d0,format=qcow2",
               "-device", "virtio-blk-pci,drive=d0,disable-legacy=on"]

        def boot(title: str) -> _SerialQemu | None:
            log(f"# {' '.join(cmd)}\n")
            vm = _SerialQemu(cmd, qmp, log)
            ok = vm.wait_for("MINIX-CS amd64", 30)
            if ok:
                _select_grub_entry(vm, build.QCOW2_SERIAL_ENTRY)
                ok = vm.wait_for("login:", 300)
            results[f"{title}: the system comes to the login prompt"] = ok
            if not ok:
                vm.stop()
                return None
            vm.type("root")
            vm.wait_for("# ", 30)
            return vm

        def repository(release: str) -> str:
            return ("mkdir -p /etc/pkg && echo 'minix: { url: \"" + url + "/" + release +
                    "\", enabled: yes, signature_type: none }' >/etc/pkg/MINIX-CS.conf")

        try:
            vm = boot("first boot")
            if vm is None:
                return _report(results, log)
            try:
                _command(vm, "route -n get default >/dev/null 2>&1 || "
                         "dhcpcd -w em0 >/dev/null 2>&1; true", 120)
                status, out = _status(vm, repository("r2") + " && minix-update -y", 1800)
                results["minix-update updates the system with the same interface"] = \
                    status == 0 and "Restart the computer" in out
                ok, out = _command(vm, "pkg query '%n=%v' | sort", 60)
                results["pkg then has the packages of the new release"] = \
                    ok and versions(out) == versions_of(index)
                ok, _ = _command(vm, "cmp /boot/minix/.temp/kernel /boot/minix_default/kernel "
                                 "&& test -d /boot/minix_default.old", 60)
                results["the new kernel is in /boot/minix_default, the old one in .old"] = ok
                ok, out = _command(vm, "pkg check -q -s -a", 900)
                results["pkg check finds no changed file after the update"] = ok
                vm.type("shutdown -r now")
                vm.wait_for("MINIX will now be", 120)
            finally:
                vm.stop()
            vm = boot("second boot")
            if vm is None:
                return _report(results, log)
            try:
                ok, out = _command(vm, "pkg query %v minix-kernel", 60)
                results["second boot: pkg has the kernel of the new release"] = \
                    ok and kernel2 in out
                _command(vm, "route -n get default >/dev/null 2>&1 || "
                         "dhcpcd -w em0 >/dev/null 2>&1; true", 120)
                status, out = _status(vm, repository("r3") + " && minix-update -y", 1800)
                results["minix-update downloads a release with a new interface"] = \
                    status == 0 and "at the next start" in out
                ok, out = _command(vm, "pkg query '%n=%v' | sort; "
                                   "cat /var/db/minix-update.pending", 60)
                results["minix-update then installs nothing before the restart"] = \
                    ok and versions(out) == versions_of(index) and f"\n{number + 1}" in out
                vm.type("shutdown -r now")
                vm.wait_for("MINIX will now be", 120)
            finally:
                vm.stop()
            # The third start installs the update and starts again by itself.
            log(f"# {' '.join(cmd)}\n")
            vm = _SerialQemu(cmd, qmp, log)
            try:
                ok = vm.wait_for("MINIX-CS amd64", 30)
                if ok:
                    _select_grub_entry(vm, build.QCOW2_SERIAL_ENTRY)
                ok = ok and vm.wait_for("The update is complete", 1800)
                # -no-reboot: QEMU ends when the system restarts.
                try:
                    ok = ok and vm.proc.wait(180) is not None
                except subprocess.TimeoutExpired:
                    ok = False
                results["third boot: /etc/rc installs the update and restarts"] = ok
            finally:
                vm.stop()
            vm = boot("fourth boot")
            if vm is not None:
                try:
                    ok, out = _command(vm, "pkg query '%n=%v' | sort; "
                                       "pkg query '%At=%Av' minix-kernel; "
                                       "test -f /var/db/minix-update.pending || echo no-pending", 60)
                    results["fourth boot: the system has the release with the new interface"] = \
                        ok and versions(out) == versions_of(index3) and \
                        f"minix_interface={number + 1}" in out and "no-pending" in out
                    ok, _ = _command(vm, "pkg check -q -s -a", 900)
                    results["fourth boot: pkg check finds no changed file"] = ok
                finally:
                    vm.stop()
        finally:
            server.shutdown()
    return _report(results, log)


def _makefs(cfg: Config, log) -> int:
    """Make UFS1 and UFS2 images larger than 2 GB with nbmakefs.

    Root cause of the failure that this suite shows: the build tools use the
    daddr_t of the host, which is 32 bits with glibc. makefs multiplied a
    sector number of type daddr_t by the sector size without a cast to off_t.
    For an offset above 2 GB the product became negative, and lseek gave
    EINVAL ("ffs_wtfs: seek error"). The disk image of an X11 build has a
    /usr larger than 2 GB.
    """
    makefs = build.tool_dir(build.obj_dir(cfg, "amd64", True)) / "bin" / "nbmakefs"
    if not makefs.is_file():
        raise HarnessError(f"no {makefs}: run 'mxh build --arch amd64 --smp' first")
    results = {}
    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        root = Path(tmp) / "root"
        root.mkdir()
        # A sparse file: makefs reads zeros and writes all the blocks.
        with open(root / "large", "wb") as f:
            f.truncate(MAKEFS_FILE_MB << 20)
        for version in (1, 2):
            image = Path(tmp) / f"ufs{version}.img"
            proc = subprocess.run(
                ["podman", "run", "--rm", "--userns=keep-id", "--security-opt",
                 "label=disable", "-v", f"{makefs}:{makefs}:ro", "-v", f"{tmp}:{tmp}",
                 build.ensure_container(cfg), str(makefs), "-t", "ffs", "-o",
                 f"version={version}", str(image), str(root)],
                capture_output=True, text=True)
            log(proc.stdout + proc.stderr)
            size = image.stat().st_size if image.exists() else 0
            results[f"makefs makes a UFS{version} image of {size >> 20} MB"] = \
                proc.returncode == 0 and size > MAKEFS_FILE_MB << 20
            image.unlink(missing_ok=True)
    return _report(results, log)


def _install_on(name: str, image: Path, tmp: Path, results: dict[str, bool], x11: bool,
                log, packages: list[str] | None = None,
                updates: tuple[Path, str] | None = None) -> None:
    """Do the install test for one disk of INSTALL_DISKS. With x11, the image
    has the sets of X11: start X on the installed system. packages are the
    packages that minix-install adds from an image from packages (mxh build
    usb --from-packages): pkg of the installed system must know them.
    updates is an ISO image of _update_catalogues() and the fingerprint file
    of its key: the first boot of the installed system gets it as a second
    disk, and minix-update must accept only the catalogue of that key."""
    machine, device, disk, size, (install_firmware, *boot_firmware) = INSTALL_DISKS[name]
    fstype = INSTALL_FSTYPES.get(name, "ufs")
    zfs = fstype == "zfs"
    # The datasets of a pool share its space; UFS has /home on a large disk.
    has_home = size > 20 or zfs
    device = [option.format(tmp=tmp) for option in device]
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", str(tmp / "other.qcow2"),
                    "1G"], check=True)
    target, stick, qmp = tmp / "target.qcow2", tmp / "stick.qcow2", tmp / "qmp.sock"
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", str(target), f"{size}G"],
                   check=True)
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b",
                    str(image), str(stick)], check=True)
    base = ["qemu-system-x86_64", "-machine", machine,
            "-accel", "kvm" if kvm_available() else "tcg",
            "-cpu", "host" if kvm_available() else "max", "-smp", "2",
            "-display", "none", "-no-reboot", "-nic", "none", "-serial", "stdio",
            # The X server of the ports uses the DRM driver of the Bochs
            # display; the X server of the sets configures its driver for
            # the VMware display automatically.
            "-vga", "std" if packages is not None else "vmware",
            "-qmp", f"unix:{qmp},server=on,wait=off",
            "-drive", f"if=none,id=target,file={target},format=qcow2", *device]
    usb = ["-drive", f"if=none,id=stick,file={stick},format=qcow2", "-device", "qemu-xhci",
           "-device", "usb-storage,drive=stick,bootindex=1", "-m", "3072"]
    # With more than 2 GB, SeaBIOS puts the registers of an NVMe controller
    # above 4 GB, and then it cannot read the disk.
    base += ["-m", "2048"]
    firmware = {"BIOS": [], "UEFI": _uefi_options(tmp)}

    def check(title: str, ok: bool) -> bool:
        results[f"{name}: {title}"] = ok
        return ok

    def finish(vm: _SerialQemu, title: str) -> None:
        for word in CONSOLE_ERRORS:
            check(f"{title}: no '{word}' on the console", word not in vm.text)

    cmd = base + usb + firmware[install_firmware]
    log(f"# {' '.join(cmd)}\n")
    vm = _SerialQemu(cmd, qmp, log)
    try:
        _select_usb_serial(vm, install_firmware == "UEFI")
        if not check("the USB image boots", vm.wait_for("login:", 300)):
            return
        check("no disk driver runs before the installation",
              "disks=no: no disk driver started." in vm.text)
        vm.type("root")
        vm.wait_for("# ", 30)
        ok, text = _command(vm, f"minix-install -n -f {fstype} {disk}", 60)
        check("minix-install -n shows the partitions",
              ok and f"{disk}s2" in text and ("/home" in text) == has_home and
              "UEFI" in text)
        # -n must not change the disk: it has no partition table.
        ok, text = _command(vm, f"lsblk -n -o PTTYPE /dev/{disk}")
        check("minix-install -n writes nothing", ok and "dos" not in text)
        # The first question is the sets (the default), the next one is the disk.
        ok, _ = _command(vm, f"printf '\\nwrong\\n' | minix-install -f {fstype} {disk} | "
                            "grep 'Nothing was changed'")
        check("minix-install stops if the name of the disk is wrong", ok)
        ok, text = _command(vm, f"lsblk -n -o PTTYPE /dev/{disk}")
        check("the disk is then not changed", ok and "dos" not in text)
        _command(vm, "echo log-of-the-installer >>/var/log/messages")
        ok, _ = _command(vm, f"minix-install -y -f {fstype} -H mxhtest "
                             f"-z America/New_York {disk}", 900)
        if not check("minix-install installs the system", ok):
            _command(vm, "tail -n 40 /tmp/minix-install.log")
            return
        if name == "virtio":
            # Install again over an MFS root file system, as on a computer
            # with an earlier installation. newfs does not write the first
            # 64 KB of the partition: the installer must clear the old MFS
            # superblock, or the boot RAM disk mounts the root as MFS.
            # Before it, s2 has a ZFS pool: newfs does not write the labels
            # at the end of the partition, and "zpool import" then found the
            # old pool, whose import writes into the new UFS.
            ok, _ = _command(vm, f"zpool create -f old /dev/{disk}s2 && zpool export old && "
                                 f"mkfs.mfs /dev/{disk}s2 && minix-install -y -H mxhtest "
                                 f"-z America/New_York {disk}", 900)
            check("minix-install installs again over an MFS root file system", ok)
            ok, text = _command(vm, f"zpool import -d /dev/{disk}s2 2>&1")
            check("no ZFS pool of the earlier installation stays on the disk",
                  "no pools available" in text and "old" not in text)
            ok, text = _command(vm, f"rootprobe -r /dev/{disk}s2")
            check("the root file system is then UFS only", ok and "ufs" in text)
        if zfs:
            # minix-install exports the pool at the end.
            ok, text = _command(vm, f"rootprobe -r /dev/{disk}s2 && "
                                f"zpool import -d /dev/{disk}s2", 120)
            check("the new pool is exported, and has no errors",
                  ok and "zfs" in text and re.search(r"^\s*state: ONLINE", text, re.M)
                  is not None and "zroot" in text)
        else:
            # With -n, fsck_ffs repairs nothing and its exit status is 0 also
            # when it finds errors. A clean check prints only the phases and
            # the totals.
            ok, _ = _command(vm, f"fsck_ffs -n /dev/{disk}s2 </dev/null >/tmp/fsck.out "
                                "2>&1 && ! grep -Ev '^\\*\\* |^[0-9]+ files, |^ *$' "
                                "/tmp/fsck.out", 120)
            check("the new root file system has no errors", ok)
        finish(vm, "installation")
        # The installation must be on the disk, not in its write cache.
        vm.cut_power()
    finally:
        vm.stop()

    token = f"install-{secrets.token_hex(4)}"
    for boot, kind in zip(("first boot", "second boot"), boot_firmware):
        cmd = base + firmware[kind]
        if updates and boot == "first boot":
            cmd += ["-drive", f"if=none,id=updates,file={updates[0]},format=raw,readonly=on",
                    "-device", "virtio-blk-pci,drive=updates,disable-legacy=on"]
        log(f"# {' '.join(cmd)}\n")
        vm = _SerialQemu(cmd, qmp, log)
        try:
            # The serial console of the installation is in the first entry.
            if not check(f"{boot}: the disk boots to the login prompt ({kind})",
                         vm.wait_for("login:", 300)):
                return
            vm.type("root")
            vm.wait_for("# ", 30)
            if boot == "first boot":
                ok, text = _command(vm, "hostname; date +%Z; mount")
                check("the host name and the time zone are set",
                      ok and "mxhtest" in text and re.search(r"^E[SD]T$", text, re.M) is not None)
                if zfs:
                    check("the root file system is the dataset zroot/ROOT",
                          "zroot/ROOT on / type zfs " in text)
                    check("/home is the dataset zroot/home",
                          "zroot/home on /home type zfs " in text)
                    ok, text = _command(vm, "zpool status -x; zpool list -H -o name,health")
                    check("the pool is healthy",
                          ok and "all pools are healthy" in text and
                          re.search(r"^zroot\s+ONLINE\s*$", text, re.M) is not None)
                else:
                    check("the root file system is on the disk, on UFS",
                          f"/dev/{disk}s2 on / type ufs " in text)
                    check("/home is on UFS", (" on /home type ufs" in text) == has_home)
                    ok, text = _command(vm, "df -k / | tail -n 1; "
                                            "lsblk -l -n -o NAME,MOUNTPOINT")
                    check("df and lsblk show the same name for the root file system",
                          f"/dev/{disk}s2 " in text and
                          re.search(rf"^{disk}s2 +/\s*$", text, re.M) is not None)
                if name == "nvme":
                    check("the disk of the other controller is there",
                          re.search(r"^nda0\s*$", text, re.M) is not None)
                ok, _ = _command(vm, "test -f /var/log/messages && "
                                    "! grep log-of-the-installer /var/log/messages")
                check("the log has no lines from before the installation", ok)
                ok, _ = _command(vm, "test ! -e /etc/rc.ramdisk && mount /boot && "
                                    "cmp /boot/minix/kernel /usr/mdec/minix/kernel && "
                                    "umount /boot")
                check("/boot has the kernel", ok)
                ok, _ = _command(vm, f"echo {token} >/root/persist && "
                                    f"echo {token} >/home/persist && sync")
                check("files are written", ok)
                ok, _ = _command(vm, "echo 'int main(void) { return 0; }' >/tmp/t.c && "
                                    "cc -o /tmp/t /tmp/t.c && /tmp/t", 120)
                check("the compiler of the set minix-comp works", ok)
                if packages:
                    # The kernel package has the boot files of the image
                    # (/boot/minix/.temp); the installed system has them on
                    # the /boot partition.
                    # A line of the console has at most MAX_CANON (255)
                    # characters: ask for a few packages in each command.
                    ok = all(_command(vm, f"pkg info -e {' '.join(packages[i:i + 8])}", 60)[0]
                             for i in range(0, len(packages), 8))
                    check("pkg knows the packages of the compiler and of X11", ok)
                    ok, _ = _command(vm, "pkg check -q -s -a 2>&1 | grep -v '^minix-kernel-' | "
                                         "tee /tmp/check; test ! -s /tmp/check", 600)
                    check("pkg finds no changed file", ok)
                    # minix-update needs the repository of MINIX-CS, and pkg
                    # accepts its catalogue only with a trusted key.
                    ok, _ = _command(vm, "pkg -vv | grep -A8 '^  MINIX-CS:' | "
                                         "grep -q 'signature_type *: *\"FINGERPRINTS\"' && "
                                         "grep -q '^fingerprint: ' "
                                         "/usr/share/keys/pkg/trusted/minix-cs-daily", 60)
                    check("pkg has the signed repository of MINIX-CS", ok)
                if packages and updates:
                    _check_updates(vm, updates[1], check)
                if name == "virtio":
                    # The power goes off while /boot is mounted (for example
                    # during an update of the kernel). The ext2 file system
                    # is then not clean, and the ext2 server does not mount
                    # it: fsck -p at the start of the system must repair it.
                    # The soft updates of UFS write their dependencies in
                    # more than one pass of the syncer: wait for them, so
                    # that only /boot is not clean after the power cut.
                    ok, _ = _command(vm, f"mount /boot && echo {token} >/boot/persist && "
                                        "sync && sleep 5 && sync && sleep 5", 60)
                    check("files are written on /boot", ok)
                    finish(vm, boot)
                    vm.cut_power()
                    continue
            else:
                ok, _ = _command(vm, f"grep {token} /root/persist && "
                                    f"grep {token} /home/persist")
                check("the files of the first boot are there", ok)
                if name == "virtio":
                    ok, _ = _command(vm, f"mount /boot && grep {token} /boot/persist && "
                                        "umount /boot")
                    check("/boot mounts after a power cut while it was mounted", ok)
                if x11:
                    _check_x11(vm, tmp.parent / "results" / f"install-x11-{name}.ppm",
                               check, log)
            vm.type("shutdown -h now")
            vm.wait_for("MINIX will now be shut down", 60)
            finish(vm, boot)
        finally:
            vm.stop()


# The checks of the ZFS service, in harness/guest/zfs, and the time limit of
# each one: redundancy.sh writes and reads 1 GB.
ZFS_CHECK_SECONDS = 400
ZFS_CHECKS = [
    ("a ZFS dataset: files, 8 processes, a snapshot and its rollback, a new "
     "mount and an import", "cc -o ufs_ops ../ufs/ufs_ops.c && "
     "cc -o ufs_stress ../ufs/ufs_stress.c", "sh files.sh"),
    ("several datasets have a mount at the same time", "true", "sh datasets.sh"),
    ("a mirror and a RAID-Z repair a damaged disk", "true", "sh redundancy.sh"),
    ("the ZFS service keeps its cache in 1/8 of the memory and gives memory "
     "back (pages of malloc(9) stayed in their size class; the ARC took 5/8 "
     "of the memory)", "true", "sh memory.sh"),
    ("a program gets the memory of the caches of the ZFS and UFS services (a "
     "page fault failed at once when VM had no free page; the caches found "
     "out about low memory only when they polled, or never)",
     "cc -o memeat memeat.c", "sh lowmem.sh"),
]
# The directory of the pools of the zfs suite: a pool is larger than /tmp.
ZFS_DIR = "/usr/tmp/zfs"
# The block pointers of harness/guest/zfs/linux-pool.tar.xz.
ZFS_LINUX_BLOCKS = 403


# The disks of the boot check, and an ID of the computer with the upper bit set.
ZFS_BOOT_DISKS = ("nda0", "nda1")
ZFS_BOOT_HOSTID = "0xfedcba98"
# The power cuts of the power-cut check.
ZFS_POWER_CUTS = 3


def _zfs_disks(node: Node) -> tuple[list[Path], list[str]]:
    """Make the empty images of the disks ZFS_BOOT_DISKS of a node.

    Return the images and the QEMU arguments that attach them as NVMe disks.
    """
    images = [node.machine.run_dir / f"zfs-{disk}.img" for disk in ZFS_BOOT_DISKS]
    extra = []
    for disk, image in zip(ZFS_BOOT_DISKS, images):
        with open(image, "wb") as f:
            f.truncate(256 << 20)
        extra += ["-drive", f"file={image},if=none,id={disk},format=raw",
                  "-device", f"nvme,drive={disk},serial={disk}"]
    return images, extra


def _zfs_boot(node: Node) -> agent.Result:
    """Make a pool on two disks, cut the power, and read the pool after a boot.

    The boot must start the drivers of the disks, import the pool of
    /etc/zfs/zpool.cache and mount its datasets. ZFS refuses a pool of a
    different computer: the ID of the computer in the pool must be the ID that
    zpool(8) gets, also if the upper bit is set.
    """
    images, extra = _zfs_disks(node)
    node.machine.stop()
    try:
        node.start(extra=extra)
        node.run_checked(f"echo {ZFS_BOOT_HOSTID} >/etc/hostid && "
                         f"sysctl -qw kern.hostid={ZFS_BOOT_HOSTID} && "
                         f"zpool create -f bootpool mirror {' '.join(ZFS_BOOT_DISKS)} && "
                         "zfs create bootpool/data && echo hello >/bootpool/data/file && "
                         "sync", timeout=120)
        node.machine.stop()
        node.start(extra=extra)
        run = node.run("zpool status bootpool; mount | grep zfs; "
                       '[ "$(cat /bootpool/data/file)" = hello ] && '
                       "zpool destroy bootpool", timeout=120)
    finally:
        node.machine.stop()
        node.start()
        for image in images:
            image.unlink(missing_ok=True)
    return run


def _zfs(cfg: Config, node: Node, log) -> int:
    """Check the user emulation of OpenZFS (docs/zfs.md).

    zdb must read a pool that ztest of Linux made, and zdb of the host, if
    there is one, must read a pool that ztest of MINIX-CS made. zdb -bcc
    examines the checksum of each block and finds blocks that no file uses.
    Return the number of failures.
    """
    failures = 0
    if node.run("test -x /usr/sbin/zdb").status != 0:
        log("SKIP  ZFS: the build was made with --no-zfs\n")
        return 0

    def result(title: str, ok: bool, output: str = "") -> None:
        nonlocal failures
        failures += not ok
        log(f"{'PASS' if ok else 'FAIL'}  {title}\n{output}\n")

    def pool_is_good(output: str) -> bool:
        return "No leaks (block sum matches space maps exactly)" in output

    node.run_checked(f"rm -rf {ZFS_DIR} && mkdir -p {ZFS_DIR}")
    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        linux, minix = Path(tmp) / "linux", Path(tmp) / "minix"
        linux.mkdir()
        minix.mkdir()
        subprocess.run(["tar", "-xJf", str(cfg.guest_dir / "zfs/linux-pool.tar.xz"),
                        "-C", str(linux)], check=True)
        node.push(sorted(linux.iterdir()), ZFS_DIR)
        run = node.run(f"zdb -e -p {ZFS_DIR} -bcc linux 2>&1", timeout=120)
        count = re.search(r"bp count: *(\d+)", run.output)
        result("zdb reads a RAID-Z pool of Linux: all checksums are correct",
               run.ok and pool_is_good(run.output) and count is not None
               and int(count[1]) == ZFS_LINUX_BLOCKS, run.output)

        # ztest asks /dev/zfs if its pool is in use: the service must run. Pools
        # with the property multihost need the ID of the computer.
        node.run_checked(f"rm -f {ZFS_DIR}/*; zpool list")
        # Many random numbers: sysctl did not take a decimal number that od
        # had filled with zeros, thus one of four computers had no ID.
        run = node.run("for i in $(seq 1 40); do rm -f /etc/hostid; "
                       "service hostid restart >/dev/null 2>&1; "
                       'id=$(sysctl -n kern.hostid); test "$id" != 0 && '
                       'test $((id)) = $(($(cat /etc/hostid))) || '
                       '{ echo "$id, not $(cat /etc/hostid)"; exit 1; }; done')
        result("the computer gets an ID (gethostid) from each random number",
               run.ok, run.output)
        # ztest does random operations on a pool, kills itself, and examines
        # the pool with zdb, again and again. With -V it gives the number of
        # kills at the end.
        run = node.run(f"cd {ZFS_DIR} && ztest -f {ZFS_DIR} -s 64m -v 1 -m 1 -K raidz -r 3 "
                       "-T 60 -P 15 -V >log 2>&1; status=$?; tail -n 40 log; exit $status",
                       timeout=300)
        result("ztest does random operations on a pool for 60 s",
               run.ok and "ASSERT" not in run.output and "died" not in run.output
               and re.search(r"^\d+ killed, [1-9]\d* completed", run.output, re.M)
               is not None, run.output)

        zdb = shutil.which("zdb", path=os.environ.get("PATH", "") + ":/usr/sbin:/sbin")
        if zdb is None:
            log("SKIP  zdb of the host reads the pool of ztest: the host has no zdb\n")
        else:
            files = node.run_checked(f"ls {ZFS_DIR}/ztest.*").output.split()
            for name in files:
                node.pull([name], minix)
            run = subprocess.run([zdb, "-e", "-p", str(minix), "-bcc", "ztest"],
                                 capture_output=True, text=True)
            result("zdb of Linux reads the pool of ztest: all checksums are correct",
                   run.returncode == 0 and pool_is_good(run.stdout),
                   run.stdout + run.stderr)
    node.run(f"rm -rf {ZFS_DIR}")
    node.push([cfg.guest_dir / "ufs"], "/tmp")
    failures += _guest_checks(cfg, node, log, "zfs", ZFS_CHECKS, ZFS_CHECK_SECONDS)
    run = _zfs_boot(node)
    result("a boot after a power failure imports a pool and mounts its datasets",
           run.ok, run.output)
    failures += _zfs_power_cut(cfg, node, log)
    return failures


def _zfs_power_cut(cfg: Config, node: Node, log) -> int:
    """Cut the power of a node while programs write to a ZFS mirror.

    harness/guest/zfs/zfs_powercut.c writes files with fsync(2) and keeps a
    log of them, while a second process writes, renames and removes files
    without fsync(2). QEMU stops after a random time. After each start, the
    pool must come back from /etc/zfs/zpool.cache, a scrub must find no
    error, and each file of the log must be complete. Return the number of
    failures.
    """
    images, extra = _zfs_disks(node)
    node.machine.stop()
    failures = 0
    try:
        node.start(extra=extra)
        # /tmp is empty after each start.
        node.run_checked("rm -rf /usr/tmp/zfscut && mkdir /usr/tmp/zfscut")
        node.push([cfg.guest_dir / "zfs/zfs_powercut.c"], "/usr/tmp/zfscut")
        node.run_checked("cd /usr/tmp/zfscut && cc -o zfs_powercut zfs_powercut.c && "
                         f"zpool create -f cutpool mirror {' '.join(ZFS_BOOT_DISKS)} && sync",
                         timeout=120)
        for cycle in range(1, ZFS_POWER_CUTS + 1):
            directory = f"/cutpool/c{cycle}"
            node.run_checked(f"mkdir {directory} && (/usr/tmp/zfscut/zfs_powercut write "
                             f"{directory} 60 >/dev/null 2>&1 &)")
            time.sleep(2 + secrets.randbelow(5000) / 1000)
            node.machine.stop(force=True)
            node.start(extra=extra)
            run = node.run(f"zpool status -x cutpool; /usr/tmp/zfscut/zfs_powercut check {directory} "
                           "&& zpool scrub -w cutpool && zpool status cutpool >/tmp/cut.st && "
                           "grep -q 'with 0 errors' /tmp/cut.st && "
                           "grep -q 'No known data errors' /tmp/cut.st || "
                           "{ cat /tmp/cut.st; exit 1; }", timeout=300)
            ok = run.ok and "FAIL" not in run.output
            failures += not ok
            log(f"{'PASS' if ok else 'FAIL'}  power cut {cycle} of {ZFS_POWER_CUTS} while "
                "programs write to a ZFS mirror: the pool comes back without errors, and "
                f"the files after fsync are complete\n{run.output}\n")
        node.run("zpool destroy cutpool; rm -rf /usr/tmp/zfscut", timeout=120)
    finally:
        node.machine.stop()
        node.start()
        for image in images:
            image.unlink(missing_ok=True)
    return failures


def run_host_suite(cfg: Config, suite: str) -> int:
    """Run a suite that does not use a node and return its number of failures."""
    results = cfg.state / "results"
    results.mkdir(parents=True, exist_ok=True)
    log_path = results / f"{_stamp()}-host-{suite}.log"
    with open(log_path, "w") as log_file:
        def log(text: str) -> None:
            log_file.write(text)
            log_file.flush()
            print(text, end="", flush=True)

        log(f"# suite {suite}, revision {build.git(cfg, 'describe', '--always', '--dirty')}\n")
        if suite == "amd64-boot":
            status = _amd64_boot(cfg, log)
        elif suite == "amd64-init":
            status = _amd64_init(cfg, log)
        elif suite == "amd64-disk":
            status = _amd64_disk(cfg, log)
        elif suite == "usb-boot":
            status = _usb_boot(cfg, log)
        elif suite == "netboot-install":
            status = _netboot_install(cfg, log)
        elif suite == "netboot-boot":
            status = _netboot_boot(cfg, log)
        elif suite == "qcow2-boot":
            status = _qcow2_boot(cfg, log)
        elif suite == "install":
            status = _install(cfg, log)
        elif suite == "install-packages":
            status = _install_packages(cfg, log)
        elif suite == "packages":
            status = _packages(cfg, log)
        elif suite == "update":
            status = _update(cfg, log)
        elif suite == "makefs":
            status = _makefs(cfg, log)
        else:
            raise HarnessError(f"unknown host suite '{suite}'")
        log(f"# {status} failures, log: {log_path}\n")
    return status


def run_tests(cfg: Config, node: Node, suite: str, only: str | None,
              echo: bool = True) -> tuple[int, Path]:
    """Run a test suite. Return its exit status and the path of its log.

    echo: also write the log to the standard output.
    """
    results = cfg.state / "results"
    results.mkdir(parents=True, exist_ok=True)
    log_path = results / f"{_stamp()}-{node.name}-{suite}.log"
    with open(log_path, "w") as log_file:
        def log(text: str) -> None:
            log_file.write(text)
            log_file.flush()
            if echo:
                print(text, end="", flush=True)

        log(f"# suite {suite} on {node.name}, build {node.info()['build']}\n")
        if suite == "smoke":
            status = _smoke(node, log)
        elif suite == "threads":
            status = _guest_checks(cfg, node, log, "threads", THREAD_CHECKS)
        elif suite == "regress":
            status = (_guest_checks(cfg, node, log, "regress", REGRESS_CHECKS)
                      + _kmess_crlf(cfg, node, log)
                      + _irq_init_rs(cfg, node, log))
        elif suite == "stress":
            status = _guest_checks(cfg, node, log, "regress", STRESS_CHECKS,
                                   STRESS_CHECK_SECONDS)
        elif suite == "halt":
            status = _halt(cfg, node, log)
        elif suite == "ufs":
            status = _guest_checks(cfg, node, log, "ufs", UFS_CHECKS,
                                   UFS_CHECK_SECONDS)
            status += _ufs_root_power_cut(node, log)
            status += _ufs_disk_power_cut(node, log)
            status += _gpt_disk(node, log)
        elif suite == "zfs":
            status = _zfs(cfg, node, log)
        elif suite == "dtrace":
            status = _guest_checks(cfg, node, log, "dtrace", DTRACE_CHECKS)
        elif suite == "bash":
            status = _guest_checks(cfg, node, log, "bash", BASH_CHECKS)
        elif suite == "libs":
            # GLib is a port.
            _install_ports(cfg, node, log)
            status = _guest_checks(cfg, node, log, "libs", LIBS_CHECKS)
        elif suite == "fbsdkpi":
            status = _fbsdkpi(cfg, node, log)
        elif suite == "battery":
            status = _battery(cfg, node, log)
        elif suite == "freebsd-runtime":
            status = _freebsd_runtime(cfg, node, log)
        elif suite == "fbsd":
            status = _fbsd(cfg, node, log)
        elif suite == "xorg":
            status = _xorg(cfg, node, log)
        elif suite == "vmthreads":
            status = _vm_threads(cfg, node, log)
        elif suite == "apic":
            status = _apic(cfg, node, log)
        elif suite == "clock":
            status = _clock(cfg, node, log)
        elif suite == "himem":
            status = _guest_checks(cfg, node, log, "himem", HIMEM_CHECKS)
        elif suite == "cmake":
            status = _cmake(cfg, node, log)
        elif suite == "curl":
            status = _curl(cfg, node, log)
        elif suite == "net":
            status = _net(cfg, node, log) + _net_cards(cfg, node, log)
        elif suite == "audio":
            status = _audio(cfg, node, log)
        elif suite == "nvme":
            status = _nvme(cfg, node, log)
        elif suite == "pkg-install":
            status = _pkg_install(cfg, node, log)
        elif suite == "pkg-publish":
            status = _pkg_publish(cfg, node, log)
        elif suite == "usb":
            status = _usb(cfg, node, log) + _usb_disk(cfg, node, log)
        elif suite == "posix":
            # Some tests need a controlling terminal (tests 3 and 36), as
            # when a user runs them from a terminal.
            ptyrun = _guest_tool(cfg, node, "ptyrun", "-lutil")
            tests = f" -t \"{only}\"" if only else ""
            status = node.run(f"{ptyrun} sh -c 'cd /usr/tests/minix-posix && "
                              f"./run{tests}'", timeout=0, on_output=log).status
        elif suite == "kyua":
            status = node.run("cd /usr/tests && kyua test; kyua report",
                              timeout=0, on_output=log).status
        else:
            raise HarnessError(f"unknown suite '{suite}': use {', '.join(SUITES)}")
        log(f"# exit status {status}, log: {log_path}\n")
    return status, log_path


# --- Benchmarks -------------------------------------------------------------

# Each benchmark is a shell command. The harness measures the wall time on the
# host and subtracts the time of an empty command (the agent overhead).
BENCHMARKS = {
    "fork_exec_500": "i=0; while [ $i -lt 500 ]; do /bin/echo >/dev/null; i=$((i+1)); done",
    "files_create_delete_1000":
        "mkdir -p /tmp/mxh_b && cd /tmp/mxh_b && i=0; "
        "while [ $i -lt 1000 ]; do : > f$i; i=$((i+1)); done; cd / && rm -rf /tmp/mxh_b",
    "fs_write_64m":
        "dd if=/dev/zero of=/usr/mxh_bench.dat bs=65536 count=1024 2>/dev/null && sync",
    "fs_read_64m": "dd if=/usr/mxh_bench.dat of=/dev/null bs=65536 2>/dev/null",
    "disk_raw_read_64m": "dd if=/dev/minix/c0d0 of=/dev/null bs=65536 count=1024 2>/dev/null",
    "compile_hello":
        "cd /tmp && printf '#include <stdio.h>\\nint main(void){puts(\"x\");return 0;}\\n'"
        " > mxh_b.c && cc -O2 -o mxh_b mxh_b.c",
}
BENCH_CLEANUP = "rm -f /usr/mxh_bench.dat /tmp/mxh_b.c /tmp/mxh_b"

# Benchmarks for a node with a virtiofs share. The host makes the input file.
SHARE_BENCH_FILE = ".mxh_bench.dat"
SHARE_BENCHMARKS = {
    "virtiofs_read_64m":
        f"dd if={SHARE_MOUNTPOINT}/{SHARE_BENCH_FILE} of=/dev/null bs=65536 2>/dev/null",
    "virtiofs_write_64m":
        f"dd if=/dev/zero of={SHARE_MOUNTPOINT}/{SHARE_BENCH_FILE}.w bs=65536 count=1024"
        " 2>/dev/null && sync",
}


def run_bench(cfg: Config, node: Node, repeat: int, label: str, boot: bool) -> Path:
    """Run the benchmarks and write the result to <state>/bench. Return its path."""
    results: dict[str, dict] = {}

    def record(name: str, samples: list[float]) -> None:
        results[name] = {"seconds": [round(s, 4) for s in samples],
                         "median": round(statistics.median(samples), 4),
                         "min": round(min(samples), 4)}
        print(f"  {name:28} median {results[name]['median']:9.3f} s   "
              f"min {results[name]['min']:9.3f} s")

    print(f"mxh: benchmarks on {node.name}, {repeat} runs each")
    if boot:
        samples = []
        for _ in range(repeat):
            node.machine.stop()
            samples.append(node.start())
        record("boot_to_agent", samples)

    node.require_running()
    overhead = statistics.median(node.run("true").seconds for _ in range(5))
    record("agent_round_trip", [overhead])
    def measure(benchmarks: dict[str, str]) -> None:
        for name, command in benchmarks.items():
            samples = []
            for _ in range(repeat):
                result = node.run_checked(command, timeout=1800)
                samples.append(max(result.seconds - overhead, 0.0))
            record(name, samples)

    measure(BENCHMARKS)
    node.run(BENCH_CLEANUP)

    share = node.share()
    if share is not None:
        bench_file = share / SHARE_BENCH_FILE
        bench_file.write_bytes(os.urandom(64 * 2**20))
        try:
            measure(SHARE_BENCHMARKS)
        finally:
            bench_file.unlink(missing_ok=True)
            Path(f"{bench_file}.w").unlink(missing_ok=True)

    snapshot = node.snapshot()
    manifest = build.manifest(snapshot)
    report = {
        "label": label,
        "time": datetime.datetime.now().isoformat(timespec="seconds"),
        "node": node.name,
        "build": snapshot.name,
        "git_rev": manifest["git_rev"],
        "dirty": manifest["dirty"],
        "host": {"machine": platform.node(), "kernel": platform.release(),
                 "kvm": kvm_available(), "memory_mb": cfg.memory_mb},
        "repeat": repeat,
        "results": results,
    }
    cfg.bench.mkdir(parents=True, exist_ok=True)
    name = f"{_stamp()}-{manifest['git_rev']}{'-' + label if label else ''}.json"
    path = cfg.bench / name
    path.write_text(json.dumps(report, indent=2) + "\n")
    print(f"mxh: result in {path}")
    return path


def load_bench(cfg: Config, name: str) -> dict:
    """Load a benchmark result by file name, path or unique part of the file name."""
    path = Path(name)
    if not path.is_file():
        matches = [p for p in sorted(cfg.bench.glob("*.json")) if name in p.name] \
            if cfg.bench.is_dir() else []
        if len(matches) != 1:
            raise HarnessError(f"'{name}' matches {len(matches)} benchmark results")
        path = matches[0]
    return json.loads(path.read_text())


def compare_bench(base: dict, other: dict) -> str:
    lines = [f"{'benchmark':28} {'base (s)':>10} {'new (s)':>10} {'change':>8}"]
    for name in base["results"]:
        if name not in other["results"]:
            continue
        old = base["results"][name]["median"]
        new = other["results"][name]["median"]
        change = f"{(new - old) / old * 100:+7.1f}%" if old else "     n/a"
        lines.append(f"{name:28} {old:10.3f} {new:10.3f} {change:>8}")
    return "\n".join(lines)
