"""Build and boot the amd64 (x86_64) port while it cannot boot to a shell.

The amd64 port has stages (see docs/amd64.md). Until stage 10 gives nodes
for amd64, the harness builds only the parts of the port that work: the
toolchain, the libraries that the kernel and the boot check link, the kernel,
and the boot check (harness/guest/amd64/bootcheck.c). The 'amd64-boot' suite
boots the kernel with qemu-system-x86_64 and reads the console.
"""

import glob
import os
import select
import subprocess
import time
from pathlib import Path

from . import build
from .config import Config, HarnessError
from .node import kvm_available

# The libraries that the kernel and the boot check link, and the C run-time
# start-up files.
LIBS = ["lib/csu", "minix/lib/libminc", "minix/lib/libsys", "minix/lib/libexec",
        "minix/lib/libtimers"]

# The kernel starts the boot module of VM (VM_PROC_NR) as the first user
# process. The kernel needs NR_BOOT_MODULES modules, but it starts only VM.
BOOT_MODULES = 12
VM_MODULE = 8

KERNEL_ARGS = "rootdevname=c0d0p0 console=tty00 consdev=com0 cttyline=0"


def obj(cfg: Config) -> Path:
    return cfg.state / "obj.amd64"


def _tooldir(cfg: Config) -> Path | None:
    found = glob.glob(str(obj(cfg) / "tooldir.*"))
    return Path(found[0]) if found else None


def kernel(cfg: Config) -> Path:
    """The kernel as an ELF32 file with the physical addresses (QEMU -kernel)."""
    return obj(cfg) / "minix" / "kernel" / "kernel32"


def bootcheck(cfg: Config) -> Path:
    return obj(cfg) / "harness" / "bootcheck"


def build_amd64(cfg: Config) -> None:
    """Build the toolchain (once), the libraries, the kernel and the boot check."""
    log = cfg.state / "build-amd64.log"
    log.unlink(missing_ok=True)
    print(f"mxh: building the amd64 kernel with {cfg.jobs} jobs (log: {log})")
    if _tooldir(cfg) is None or not (_tooldir(cfg) / "bin" / "nbmake-amd64").exists():
        build.run_in_container(cfg, ["sh", "build.sh", "-j", str(cfg.jobs), "-m", "amd64",
                                     "-O", str(obj(cfg)), "-U", "-u", "tools"], {}, log)
    tools = _tooldir(cfg) / "bin"
    make = f"{tools}/nbmake-amd64"
    destdir = obj(cfg) / "destdir.amd64"
    out = bootcheck(cfg)
    jobs = f"-j {cfg.jobs}"
    steps = [
        # Some directories, for example VM, fail until their port is done.
        # The steps that follow fail if a header that they need is missing.
        f"{{ {make} -k {jobs} obj >/dev/null 2>&1 || true; }}",
        f"{{ {make} -k {jobs} includes >/dev/null 2>&1 || true; }}",
        *(f"(cd {d} && {make} {jobs} dependall && {make} install)" for d in LIBS),
        f"(cd minix/kernel && {make} {jobs} dependall)",
        f"mkdir -p {out.parent}",
        f"{tools}/x86_64-elf64-minix-clang --sysroot={destdir} -D_MINIX_SYSTEM -D_SYSTEM"
        f" -O2 -Wall -Werror -static -nodefaultlibs -o {out}"
        f" harness/guest/amd64/bootcheck.c -lsys -lminc",
    ]
    build.run_in_container(cfg, ["sh", "-ec", " && ".join(steps)], {}, log)
    print(f"mxh: amd64 kernel {kernel(cfg)}")


def boot(cfg: Config, log, wait_for: str, timeout: float = 120) -> str:
    """Boot the amd64 kernel with the boot check as VM. Return the console
    text when it contains wait_for, or when the time is out.

    The kernel cannot power off QEMU without ACPI, so the harness stops
    QEMU. It waits a short time after wait_for to see a fault that follows.
    """
    for path in (kernel(cfg), bootcheck(cfg)):
        if not path.exists():
            raise HarnessError(f"{path} is missing: run 'mxh build --arch amd64'")
    modules = ",".join([str(bootcheck(cfg))] * BOOT_MODULES)
    cmd = ["qemu-system-x86_64", "-machine", "pc", "-accel", "kvm" if kvm_available() else "tcg",
           "-cpu", "host" if kvm_available() else "max", "-m", "512", "-display", "none",
           "-no-reboot", "-serial", "stdio", "-kernel", str(kernel(cfg)),
           "-initrd", modules, "-append", KERNEL_ARGS]
    log(f"# {' '.join(cmd)}\n")
    console = ""
    with subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          stdin=subprocess.DEVNULL) as proc:
        os.set_blocking(proc.stdout.fileno(), False)
        deadline = time.monotonic() + timeout
        settle = None
        while time.monotonic() < (settle or deadline) and proc.poll() is None:
            ready, _, _ = select.select([proc.stdout], [], [], 0.2)
            if ready:
                data = proc.stdout.read() or b""
                text = data.decode(errors="replace").replace("\r", "")
                console += text
                log(text)
            if settle is None and wait_for in console:
                settle = time.monotonic() + 2
        proc.kill()
    return console
