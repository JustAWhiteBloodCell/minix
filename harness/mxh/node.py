"""Start, stop and connect to MINIX nodes (QEMU virtual machines).

Each node has a directory below <state>/nodes/<name> with its disks and
settings, and a runtime directory (short paths for UNIX sockets) with its
sockets, PID file and logs:

    disk.qcow2    copy-on-write disk, backed by the disk image of a build
    xfer.img      raw transfer disk (virtio-blk c1d0), holds one tar archive
    node.json     build snapshot and settings of the node
    console.sock  first serial port (tty00): system console, login prompt
    agent.sock    second serial port (tty01): command agent, see agent.py
    qmp.sock      QEMU Machine Protocol

All nodes of one state directory share a private network segment ("lan",
second network card). The first network card uses QEMU user networking and
forwards a host port to guest TCP port 22.
"""

import hashlib
import json
import os
import shlex
import shutil
import signal
import socket
import subprocess
import tarfile
import time
from dataclasses import dataclass
from pathlib import Path

from . import build, capture, qemu
from .agent import Agent, Result
from .channel import Qmp
from .config import MAX_NODES, Config, HarnessError

XFER_SIZE = 512 * 2**20
XFER_DEVICE = "/dev/minix/c1d0"
DISK_PCI_SLOT = 0x10  # PCI slot of the system disk; the transfer disk is next
# user_exceptions=1: the kernel reports each CPU exception of a user process
# on the console (see "Captures of stuck nodes" in README.md).
# no_apic=0 acpi=1: the kernel uses the local APIC and the I/O APIC, and the
# ACPI driver gives the PCI interrupt routing, as on real hardware.
KERNEL_ARGS = ("rootdevname=c0d0p0 console=tty00 consdev=com0 "
               "user_exceptions=1 no_apic=0 acpi=1")
VIRTIOFSD_PATHS = ("/usr/libexec/virtiofsd", "/usr/lib/qemu/virtiofsd")
SHARE_TAG = "host"
SHARE_MOUNTPOINT = "/mnt/host"
# Display devices. The VGA device is a VMware SVGA II: Xorg configures its
# vmware driver automatically. The second device is a Bochs display, for the
# MINIX fb driver (/dev/fb0).
FB_DISPLAY_ID = "fbdisplay"
BOOT_TIMEOUT = 180.0
STOP_TIMEOUT = 60.0


def kvm_available() -> bool:
    return os.access("/dev/kvm", os.R_OK | os.W_OK)


def _free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def _pid_alive(pid: int) -> bool:
    try:
        cmdline = Path(f"/proc/{pid}/cmdline").read_bytes()
    except OSError:
        return False
    return b"qemu-system" in cmdline


@dataclass
class Machine:
    """The files of one QEMU process: sockets, PID file and logs."""

    name: str
    run_dir: Path

    @property
    def console_sock(self) -> Path:
        return self.run_dir / "console.sock"

    @property
    def agent_sock(self) -> Path:
        return self.run_dir / "agent.sock"

    @property
    def qmp_sock(self) -> Path:
        return self.run_dir / "qmp.sock"

    @property
    def pidfile(self) -> Path:
        return self.run_dir / "qemu.pid"

    @property
    def console_log(self) -> Path:
        return self.run_dir / "console.log"

    @property
    def qemu_log(self) -> Path:
        return self.run_dir / "qemu.log"

    @property
    def runtime_file(self) -> Path:
        return self.run_dir / "runtime.json"

    @property
    def virtiofs_sock(self) -> Path:
        return self.run_dir / "virtiofs.sock"

    @property
    def virtiofsd_pidfile(self) -> Path:
        return self.run_dir / "virtiofsd.pid"

    def pid(self) -> int | None:
        try:
            pid = int(self.pidfile.read_text().strip())
        except (OSError, ValueError):
            return None
        return pid if _pid_alive(pid) else None

    def running(self) -> bool:
        return self.pid() is not None

    def runtime(self) -> dict:
        try:
            return json.loads(self.runtime_file.read_text())
        except OSError:
            return {}

    def agent(self) -> Agent:
        return Agent(self.agent_sock, self.run_dir / "agent.lock")

    def _start_virtiofsd(self, share: Path, memory_mb: int) -> list[str]:
        """Start virtiofsd for a host directory. Return the QEMU arguments for the device."""
        daemon = next((p for p in VIRTIOFSD_PATHS if os.access(p, os.X_OK)), None) \
            or shutil.which("virtiofsd")
        if daemon is None:
            raise HarnessError("virtiofsd is missing: install the virtiofsd package")
        if not share.is_dir():
            raise HarnessError(f"the share {share} is not a directory")
        self.virtiofs_sock.unlink(missing_ok=True)
        log = open(self.run_dir / "virtiofsd.log", "w")
        # As a normal user, virtiofsd cannot use its sandbox.
        proc = subprocess.Popen(
            [daemon, f"--socket-path={self.virtiofs_sock}", f"--shared-dir={share}",
             "--sandbox=none", "--cache=auto"],
            stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
        self.virtiofsd_pidfile.write_text(f"{proc.pid}\n")
        deadline = time.monotonic() + 10
        while not self.virtiofs_sock.exists():
            if proc.poll() is not None or time.monotonic() > deadline:
                raise HarnessError(f"virtiofsd did not start; see {log.name}")
            time.sleep(0.05)
        # vhost-user needs all guest memory in a shared memory object.
        return ["-object", f"memory-backend-memfd,id=mem,size={memory_mb}M,share=on",
                "-machine", "memory-backend=mem",
                "-chardev", f"socket,id=vfs,path={self.virtiofs_sock}",
                "-device", f"vhost-user-fs-pci,chardev=vfs,tag={SHARE_TAG}"]

    def _stop_virtiofsd(self) -> None:
        try:
            pid = int(self.virtiofsd_pidfile.read_text())
            if b"virtiofsd" in Path(f"/proc/{pid}/cmdline").read_bytes():
                os.kill(pid, signal.SIGTERM)
        except (OSError, ValueError):
            pass
        self.virtiofsd_pidfile.unlink(missing_ok=True)

    def launch(self, cfg: Config, snapshot: Path, disks: list[Path], index: int,
               network: bool, gui: bool, extra: list[str],
               share: Path | None = None, memory_mb: int | None = None,
               cpus: int | None = None, ktrace: int | None = None,
               boot_opts: list[str] | None = None, root_bus: str = "virtio",
               host_cpus: str | None = None) -> None:
        """Start QEMU. host_cpus limits QEMU to these host CPUs (taskset -c)."""
        memory_mb = memory_mb or cfg.memory_mb
        if self.running():
            raise HarnessError(f"{self.name} runs already")
        self.run_dir.mkdir(parents=True, exist_ok=True)
        for path in (self.console_sock, self.agent_sock, self.qmp_sock, self.pidfile):
            path.unlink(missing_ok=True)

        manifest = build.manifest(snapshot)
        modules = ",".join(str(snapshot / m) for m in manifest["modules"])
        arch = manifest.get("arch", "i386")
        cpus = cpus or (2 if manifest.get("smp") else 1)
        # QEMU uses the first accelerator that works: an "-accel" in the
        # extra arguments replaces the default.
        accel = [] if "-accel" in extra else ["-accel", "kvm" if kvm_available() else "tcg"]
        # With KVM, the CPU of the host: the default CPU of QEMU (qemu64) has
        # no AES-NI, SSE4.1 or AVX, thus the tests would not run these code
        # paths. A "-cpu" in the extra arguments replaces it.
        cpu = ["-cpu", "host"] if kvm_available() and "-cpu" not in extra else []
        cmd = [
            "qemu-system-i386" if arch == "i386" else "qemu-system-x86_64",
            "-name", f"mxh-{self.name}",
            "-machine", "pc", *accel, *cpu,
            "-m", str(memory_mb), "-smp", str(cpus),
            "-kernel", str(snapshot / manifest.get("boot_kernel", "kernel")),
            "-initrd", modules,
            "-append", " ".join([KERNEL_ARGS, *([f"ktrace={ktrace:#x}"] if ktrace else []),
                                 *(["nvme=yes"] if root_bus == "nvme" else []),
                                 *(boot_opts or [])]),
            "-chardev", (f"socket,id=con,path={self.console_sock},server=on,wait=off,"
                         f"logfile={self.console_log},logappend=on"),
            "-serial", "chardev:con",
            "-chardev", f"socket,id=agt,path={self.agent_sock},server=on,wait=off",
            "-serial", "chardev:agt",
            "-qmp", f"unix:{self.qmp_sock},server=on,wait=off",
            "-pidfile", str(self.pidfile), "-daemonize",
        ]
        cmd += ["-vga", "vmware", "-device", f"bochs-display,id={FB_DISPLAY_ID}"]
        cmd += [] if gui else ["-display", "none"]
        for unit, disk in enumerate(disks):
            # Modern virtio-blk devices. The fixed PCI slots keep the order:
            # instance 0 of virtio_blk is c0d0, instance 1 is c1d0. With
            # root_bus "nvme", the system disk (unit 0) is an NVM Express
            # controller: the ramdisk starts nvme for c0d0 (boot option
            # nvme=yes), and rc.local starts virtio_blk instance 0 for c1d0.
            fmt = "qcow2" if disk.suffix == ".qcow2" else "raw"
            cache = "writeback" if unit == 0 else "writethrough"
            cmd += ["-drive", f"file={disk},if=none,id=disk{unit},format={fmt},cache={cache}"]
            if unit == 0 and root_bus == "nvme":
                cmd += ["-device", (f"nvme,drive=disk0,serial=mxh-{self.name},"
                                    f"addr={DISK_PCI_SLOT:#x}")]
            else:
                cmd += ["-device", (f"virtio-blk-pci,drive=disk{unit},disable-legacy=on,"
                                    f"addr={DISK_PCI_SLOT + unit:#x}")]

        runtime = {"index": index}
        if network:
            ssh_port = _free_port()
            lan_port = _lan_port(cfg)
            # The first card (em0) is an 82540EM, which has only an INTx
            # interrupt. The second card (em1) is an 82574L, which has MSI.
            cmd += ["-netdev", f"user,id=wan,hostfwd=tcp:127.0.0.1:{ssh_port}-:22",
                    "-device", f"e1000,netdev=wan,mac=52:54:00:4d:58:{index:02x}",
                    "-netdev", f"socket,id=lan,mcast=230.77.88.1:{lan_port}",
                    "-device", f"e1000e,netdev=lan,mac=52:54:00:4d:4c:{index:02x}"]
            runtime.update(ssh_port=ssh_port, lan_port=lan_port)
        else:
            cmd += ["-nic", "none"]  # QEMU adds a network card by default.
        if share is not None:
            cmd += self._start_virtiofsd(share, memory_mb)
            runtime["share"] = str(share)
        cmd += extra
        if host_cpus:
            cmd = ["taskset", "-c", host_cpus, *cmd]
        runtime["command"] = cmd

        with open(self.qemu_log, "w") as log:
            result = subprocess.run(qemu.command(cmd), stdout=log,
                                    stderr=subprocess.STDOUT)
        if result.returncode != 0:
            self._stop_virtiofsd()
            raise HarnessError(f"QEMU did not start:\n{self.qemu_log.read_text()}")
        runtime["started"] = time.time()
        self.runtime_file.write_text(json.dumps(runtime, indent=2) + "\n")

    def wait_ready(self, timeout: float = BOOT_TIMEOUT) -> float:
        """Wait until the agent answers. Return the time from start to ready."""
        agent = self.agent()
        started = self.runtime().get("started", time.time())
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if not self.running():
                raise HarnessError(f"{self.name} stopped while it booted; "
                                   f"see {self.console_log}")
            if agent.ping(timeout=2):
                agent.install_helper()
                return time.time() - started
            time.sleep(1)
        raise HarnessError(f"{self.name}: the agent did not answer in {timeout:.0f} s; "
                           f"see {self.console_log}")

    def stop(self, force: bool = False, timeout: float = STOP_TIMEOUT) -> None:
        try:
            self._stop_qemu(force, timeout)
        finally:
            self._stop_virtiofsd()

    def _stop_qemu(self, force: bool, timeout: float) -> None:
        pid = self.pid()
        if pid is None:
            return
        if not force:
            # Use the framed agent protocol: with a raw send and an immediate
            # close, QEMU can drop the bytes before the guest reads them.
            # The poweroff starts after the agent replies.
            try:
                self.agent().run("sync; (sleep 1; poweroff) >/dev/null 2>&1 &", timeout=10)
            except (HarnessError, TimeoutError, OSError):
                pass
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline and self.running():
                time.sleep(0.5)
        if self.running():
            try:
                with Qmp(self.qmp_sock) as qmp:
                    qmp.execute("quit")
            except (HarnessError, OSError):
                os.kill(pid, signal.SIGTERM)
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline and self.running():
                time.sleep(0.2)
        if self.running():
            os.kill(pid, signal.SIGKILL)


def _lan_port(cfg: Config) -> int:
    """Return the multicast port of the private network. Each state directory has its own."""
    digest = hashlib.sha256(str(cfg.state).encode()).digest()
    return 20000 + int.from_bytes(digest[:2]) % 10000


def run_root(cfg: Config) -> Path:
    """Return a short directory for UNIX sockets (their paths must be short)."""
    base = Path(os.environ.get("XDG_RUNTIME_DIR") or "/tmp")
    digest = hashlib.sha256(str(cfg.state).encode()).hexdigest()[:10]
    return base / f"mxh-{digest}"


# --- Nodes ----------------------------------------------------------------

class Node:
    def __init__(self, cfg: Config, name: str):
        if name.isdigit():
            name = f"node{name}"
        if not name.startswith("node") or not name[4:].isdigit() \
                or not 1 <= int(name[4:]) <= MAX_NODES:
            raise HarnessError(f"node names are node1 to node{MAX_NODES}, not '{name}'")
        self.cfg = cfg
        self.name = name
        self.index = int(name[4:])
        self.dir = cfg.nodes / name
        self.machine = Machine(name, run_root(cfg) / name)

    @property
    def disk(self) -> Path:
        return self.dir / "disk.qcow2"

    @property
    def xfer(self) -> Path:
        return self.dir / "xfer.img"

    @property
    def info_file(self) -> Path:
        return self.dir / "node.json"

    def exists(self) -> bool:
        return self.info_file.is_file()

    def info(self) -> dict:
        if not self.exists():
            raise HarnessError(f"{self.name} does not exist; run 'mxh up {self.name}'")
        return json.loads(self.info_file.read_text())

    def snapshot(self) -> Path:
        return build.resolve(self.cfg, self.info()["build"])

    def create(self, build_name: str | None) -> None:
        """Make the disks of the node from a build snapshot (default: the latest)."""
        snapshot = build.resolve(self.cfg, build_name)
        self.dir.mkdir(parents=True, exist_ok=True)
        self.disk.unlink(missing_ok=True)
        subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw",
                        "-b", str(snapshot / build.DISK_IMAGE), str(self.disk)], check=True)
        with open(self.xfer, "wb") as xfer:
            xfer.truncate(XFER_SIZE)
        info = {"build": snapshot.name, "created": time.time()}
        self.info_file.write_text(json.dumps(info, indent=2) + "\n")

    def share(self) -> Path | None:
        share = self.info().get("share")
        return Path(share) if share else None

    def memory_mb(self) -> int | None:
        """The memory size of the node in MB (None: the default of the harness)."""
        return self.info().get("memory_mb")

    def set_memory_mb(self, memory_mb: int | None) -> None:
        """Set the memory size of the node for its next start (None: the default)."""
        info = self.info()
        info["memory_mb"] = memory_mb
        self.info_file.write_text(json.dumps(info, indent=2) + "\n")

    def cpus(self) -> int | None:
        """The number of CPUs of the node (None: the default for its build)."""
        return self.info().get("cpus")

    def set_cpus(self, cpus: int | None) -> None:
        """Set the number of CPUs of the node for its next start (None: the default)."""
        info = self.info()
        info["cpus"] = cpus
        self.info_file.write_text(json.dumps(info, indent=2) + "\n")

    def ktrace(self) -> int | None:
        """The classes of the kernel event trace of the node (None: no trace)."""
        return self.info().get("ktrace")

    def set_ktrace(self, mask: int | None) -> None:
        """Set the classes of the kernel event trace for the next start."""
        info = self.info()
        info["ktrace"] = mask
        self.info_file.write_text(json.dumps(info, indent=2) + "\n")

    def root_bus(self) -> str:
        """The bus of the system disk of the node: "virtio" or "nvme"."""
        return self.info().get("root_bus") or "virtio"

    def set_root_bus(self, bus: str | None) -> None:
        """Set the bus of the system disk for the next start (None: virtio)."""
        info = self.info()
        info["root_bus"] = bus
        self.info_file.write_text(json.dumps(info, indent=2) + "\n")

    def boot_opts(self) -> list[str]:
        """The boot options of the node that the harness adds (NAME=VALUE)."""
        return self.info().get("boot_opts", [])

    def set_boot_opts(self, opts: list[str]) -> None:
        """Set the added boot options for the next start ([]: none)."""
        info = self.info()
        info["boot_opts"] = opts
        self.info_file.write_text(json.dumps(info, indent=2) + "\n")

    def set_share(self, share: Path | None) -> None:
        """Set the host directory that the node mounts on /mnt/host (None: no share)."""
        info = self.info()
        info["share"] = str(share.resolve()) if share else None
        self.info_file.write_text(json.dumps(info, indent=2) + "\n")

    def start(self, gui: bool = False, extra: list[str] | None = None,
              wait: bool = True, host_cpus: str | None = None) -> float | None:
        share = self.share()
        self.machine.launch(self.cfg, self.snapshot(), [self.disk, self.xfer],
                            index=self.index, network=True, gui=gui, extra=extra or [],
                            share=share, memory_mb=self.memory_mb(), cpus=self.cpus(),
                            ktrace=self.ktrace(), boot_opts=self.boot_opts(),
                            root_bus=self.root_bus(), host_cpus=host_cpus)
        if not wait:
            return None
        seconds = self.wait_ready()
        if share is not None:
            self.run_checked(f"mkdir -p {SHARE_MOUNTPOINT} && "
                             f"mount -t virtiofs -o tag={SHARE_TAG} none {SHARE_MOUNTPOINT}",
                             timeout=60)
        return seconds

    def wait_ready(self) -> float:
        """Wait until the agent of a started node answers. Return the boot time.

        If the guest runs but does not answer, capture it for 'mxh inspect'.
        """
        try:
            return self.machine.wait_ready()
        except HarnessError as err:
            if not self.machine.running():
                raise
            raise HarnessError(f"{err}; {capture.capture_on_failure(self, f'boot: {err}')}") \
                from None

    def destroy(self) -> None:
        self.machine.stop(force=True)
        shutil.rmtree(self.dir, ignore_errors=True)
        shutil.rmtree(self.machine.run_dir, ignore_errors=True)

    def require_running(self) -> None:
        if not self.machine.running():
            raise HarnessError(f"{self.name} does not run; run 'mxh up {self.name}'")

    def send_input(self, events: list[dict]) -> None:
        """Send keyboard and mouse events (QMP input-send-event) to the node."""
        self.require_running()
        with Qmp(self.machine.qmp_sock) as qmp:
            qmp.execute("input-send-event", events=events)

    def screenshot(self, path: Path, fmt: str = "png", device: str | None = None) -> None:
        """Write a screen of the node to a file (format "png" or "ppm").

        The default is the VGA screen; FB_DISPLAY_ID gives the /dev/fb0 screen.
        """
        self.require_running()
        arguments = {"filename": str(path.resolve()), "format": fmt}
        if device:
            arguments["device"] = device
        with Qmp(self.machine.qmp_sock) as qmp:
            qmp.execute("screendump", **arguments)

    def run(self, command: str, timeout: float = 600, on_output=None) -> Result:
        self.require_running()
        return self.machine.agent().run(command, timeout, on_output)

    def run_checked(self, command: str, timeout: float = 600) -> Result:
        result = self.run(command, timeout)
        if not result.ok:
            raise HarnessError(f"{self.name}: '{command}' failed with status "
                               f"{result.status}:\n{result.output}")
        return result

    # --- File transfer through the transfer disk ---

    def push(self, sources: list[Path], guest_dir: str) -> None:
        """Copy host files and directories into a guest directory."""
        self.require_running()
        with open(self.xfer, "r+b") as xfer:
            with tarfile.open(fileobj=xfer, mode="w", format=tarfile.USTAR_FORMAT) as tar:
                for source in sources:
                    tar.add(source, arcname=source.name)
            if xfer.tell() > XFER_SIZE:
                xfer.truncate(XFER_SIZE)
                raise HarnessError(f"the files are larger than the transfer disk "
                                   f"({XFER_SIZE // 2**20} MiB)")
            xfer.flush()
            os.fsync(xfer.fileno())
        dest = shlex.quote(guest_dir)
        self.run_checked(f"mkdir -p {dest} && cd {dest} && tar -xpf {XFER_DEVICE}")

    def pull(self, guest_paths: list[str], host_dir: Path) -> None:
        """Copy guest files and directories into a host directory."""
        members = " ".join(
            f"-C {shlex.quote(os.path.dirname(p.rstrip('/')) or '/')} "
            f"{shlex.quote(os.path.basename(p.rstrip('/')))}" for p in guest_paths)
        self.run_checked(f"tar -cf {XFER_DEVICE} {members} && sync")
        host_dir.mkdir(parents=True, exist_ok=True)
        with open(self.xfer, "rb") as xfer, tarfile.open(fileobj=xfer, mode="r:") as tar:
            tar.extractall(host_dir, filter="data")
