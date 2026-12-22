"""Capture the state of a node, and start a node again from a capture.

A capture is a directory below <state>/captures/<name> with:

    capture.json    node, build, reason, time, and the QEMU command
    memory.elf      all guest physical memory (ELF, from dump-guest-memory)
    registers.txt   the registers of all CPUs ('info registers -a')
    lapic.txt       the local APIC of each CPU ('info lapic N'): the IRR,
                    the ISR and the timer show an interrupt that no CPU took
    vmstate         the full machine state, for 'mxh revive' (can be absent)
    disk.qcow2      copy of the node disk at the time of the capture
    xfer.img        copy of the transfer disk
    console.log     the console log of the node
    screen.png      the VGA screen

The guest stops during the capture. 'mxh inspect' reads memory.elf with the
symbols of the build of the node.
"""

import datetime
import json
import shutil
import socket
import subprocess
import time
from pathlib import Path

from . import qemu
from .channel import Qmp
from .config import Config, HarnessError

MANIFEST = "capture.json"
MEMORY = "memory.elf"
REGISTERS = "registers.txt"
LAPIC = "lapic.txt"
VMSTATE = "vmstate"
QMP_TIMEOUT = 600.0


def captures_dir(cfg: Config) -> Path:
    return cfg.state / "captures"


def resolve(cfg: Config, name: str | None) -> Path:
    """Return the directory of a capture. No name or "latest" means the latest capture."""
    if name and Path(name).is_dir():
        path = Path(name)
    else:
        found = list_captures(cfg)
        if not found:
            raise HarnessError("there are no captures; run 'mxh capture NODE'")
        if name in (None, "latest"):
            path = captures_dir(cfg) / found[-1]["name"]
        else:
            path = captures_dir(cfg) / name
    if not (path / MANIFEST).is_file():
        raise HarnessError(f"no capture '{name}' in {captures_dir(cfg)}")
    return path


def manifest(path: Path) -> dict:
    return json.loads((path / MANIFEST).read_text())


def list_captures(cfg: Config) -> list[dict]:
    root = captures_dir(cfg)
    if not root.is_dir():
        return []
    return [manifest(p) for p in sorted(root.iterdir()) if (p / MANIFEST).is_file()]


def _copy(source: Path, dest: Path) -> None:
    # A reflink copy is instant on file systems that support it.
    subprocess.run(["cp", "--reflink=auto", "--sparse=always", str(source), str(dest)],
                   check=True)


def _wait_migration(qmp: Qmp) -> dict:
    while True:
        status = qmp.execute("query-migrate")
        if status.get("status") in ("completed", "failed", "cancelled"):
            return status
        time.sleep(0.2)


def capture(node, reason: str, resume: bool = False) -> Path:
    """Stop the guest of a running node and save its state. Return the capture directory.

    With resume, the guest continues after the capture. Otherwise it stays
    stopped, so that you can examine it more or stop the node.
    """
    node.require_running()
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    dest = captures_dir(node.cfg) / f"{stamp}-{node.name}"
    dest.mkdir(parents=True)
    runtime = node.machine.runtime()
    info = {"name": dest.name, "node": node.name, "build": node.info()["build"],
            "reason": reason, "created": datetime.datetime.now().isoformat(timespec="seconds"),
            "command": runtime.get("command", []), "files": []}

    with Qmp(node.machine.qmp_sock, timeout=QMP_TIMEOUT) as qmp:
        info["guest_status"] = qmp.execute("query-status").get("status")
        qmp.execute("stop")
        registers = qmp.execute("human-monitor-command", **{"command-line": "info registers -a"})
        (dest / REGISTERS).write_text(registers)
        info["files"].append(REGISTERS)
        lapic = []
        for cpu in range(len(qmp.execute("query-cpus-fast"))):
            lapic.append(qmp.execute("human-monitor-command",
                                     **{"command-line": f"info lapic {cpu}"}))
        (dest / LAPIC).write_text("\n".join(lapic))
        info["files"].append(LAPIC)
        try:
            qmp.execute("screendump", filename=str(dest / "screen.png"), format="png")
            info["files"].append("screen.png")
        except HarnessError:
            pass
        qmp.execute("dump-guest-memory", paging=False, protocol=f"file:{dest / MEMORY}")
        info["files"].append(MEMORY)

        # The machine state lets 'mxh revive' start the guest again at this
        # point. QEMU refuses it for some devices, for example virtiofs.
        try:
            qmp.execute("migrate", uri=f"file:{dest / VMSTATE}")
            status = _wait_migration(qmp)
            if status.get("status") == "completed":
                info["files"].append(VMSTATE)
            else:
                info["vmstate_error"] = status.get("error-desc", status.get("status"))
        except HarnessError as err:
            info["vmstate_error"] = str(err)

        # The guest is stopped, so the disks do not change during the copy.
        for disk in (node.disk, node.xfer):
            _copy(disk, dest / disk.name)
            info["files"].append(disk.name)
        if node.machine.console_log.is_file():
            shutil.copy2(node.machine.console_log, dest / "console.log")
            info["files"].append("console.log")

        (dest / MANIFEST).write_text(json.dumps(info, indent=2) + "\n")
        if resume:
            qmp.execute("cont")
    return dest


def capture_on_failure(node, reason: str) -> str:
    """Capture a node that does not answer. Return a line for the error message."""
    try:
        path = capture(node, reason)
    except (HarnessError, OSError, subprocess.CalledProcessError) as err:
        return f"the capture failed: {err}"
    return f"the guest is stopped; capture: {path} (see 'mxh inspect')"


# --- Revive -------------------------------------------------------------------

def _free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def _option_value(value: str, key: str) -> str | None:
    for part in value.split(","):
        if part.startswith(f"{key}="):
            return part[len(key) + 1:]
    return None


def revive_command(cap: Path, run_dir: Path, gdb_port: int, gui: bool = False) -> list[str]:
    """Make a QEMU command that loads the machine state of a capture.

    The new machine uses copies of the disks of the capture, its own sockets
    and no network peers. It stays stopped, with a GDB server on gdb_port.
    """
    info = manifest(cap)
    if VMSTATE not in info["files"]:
        raise HarnessError(f"the capture has no machine state: "
                           f"{info.get('vmstate_error', 'unknown error')}")
    command = list(info["command"])
    out = [command[0]]
    i = 1
    while i < len(command):
        arg = command[i]
        value = command[i + 1] if i + 1 < len(command) else ""
        has_value = i + 1 < len(command) and not value.startswith("-")
        i += 2 if has_value else 1
        if arg == "-daemonize" or (arg == "-display" and gui):
            continue
        if arg == "-pidfile":
            value = str(run_dir / "qemu.pid")
        elif arg == "-qmp":
            value = f"unix:{run_dir / 'qmp.sock'},server=on,wait=off"
        elif arg == "-chardev":
            ident = _option_value(value, "id")
            value = f"socket,id={ident},path={run_dir / (ident + '.sock')},server=on,wait=off"
        elif arg == "-drive":
            name = Path(_option_value(value, "file") or "").name
            value = ",".join(p if not p.startswith("file=") else f"file={run_dir / name}"
                             for p in value.split(","))
        elif arg == "-netdev":
            # Keep the device, but connect it to nothing.
            value = f"user,id={_option_value(value, 'id')},restrict=on"
        out += [arg, value] if has_value else [arg]
    out += ["-incoming", f"file:{cap / VMSTATE}", "-S",
            "-gdb", f"tcp:127.0.0.1:{gdb_port}"]
    return out


def revive(cfg: Config, cap: Path, run_dir: Path, gui: bool = False) -> tuple[subprocess.Popen, int]:
    """Start a stopped machine from a capture. Return the QEMU process and the GDB port."""
    run_dir.mkdir(parents=True, exist_ok=True)
    for disk in ("disk.qcow2", "xfer.img"):
        _copy(cap / disk, run_dir / disk)
    port = _free_port()
    command = revive_command(cap, run_dir, port, gui=gui)
    log = open(run_dir / "qemu.log", "w")
    proc = subprocess.Popen(qemu.command(command), stdout=log, stderr=subprocess.STDOUT)
    return proc, port
