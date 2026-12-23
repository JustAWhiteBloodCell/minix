"""Build and boot the amd64 (x86_64) port while it has no nodes.

The amd64 port has stages (see docs/amd64.md). Until stage 10 gives nodes
for amd64, the harness builds only the parts of the port that work: the
toolchain, the libraries, the kernel, the boot modules with the boot RAM
disk, and two check programs:

  - harness/guest/amd64/bootcheck.c replaces all boot modules. The
    'amd64-boot' suite checks the kernel entries with it.
  - harness/guest/amd64/initcheck.c replaces the init module. The
    'amd64-init' suite checks the system servers with it.

The suites boot the kernel with qemu-system-x86_64 and read the console.
"""

import os
import select
import subprocess
import time
from pathlib import Path

from . import build, qemu
from .config import Config, HarnessError
from .node import kvm_available

# The libraries. 'lib' has the C run-time start-up files and libc.
LIBS = ["lib", "minix/lib"]

# The boot modules, in the order of releasetools/Makefile, as paths of the
# programs relative to the object directory. The memory driver contains the
# boot RAM disk.
MODULES = ["minix/servers/ds/ds", "minix/servers/rs/rs", "minix/servers/pm/pm",
           "minix/servers/sched/sched", "minix/servers/vfs/vfs",
           "minix/drivers/storage/memory/memory", "minix/drivers/tty/tty/tty",
           "minix/servers/mib/mib", "minix/servers/vm/vm", "minix/fs/pfs/pfs",
           "minix/fs/mfs/mfs", "sbin/init/init"]
INIT_MODULE = len(MODULES) - 1

# The programs of the boot RAM disk (PROGRAMS in
# minix/drivers/storage/ramdisk/Makefile).
RAMDISK_PROGRAMS = [
    "bin/sh", "minix/commands/cdprobe", "minix/commands/fsck.mfs",
    "minix/commands/loadramdisk", "minix/commands/minix-service",
    "minix/commands/mount", "minix/commands/sysenv", "minix/commands/umount",
    "minix/drivers/bus/pci", "minix/drivers/hid/pckbd", "minix/drivers/power/acpi",
    "minix/drivers/storage/ahci", "minix/drivers/storage/at_wini",
    "minix/drivers/storage/floppy", "minix/drivers/storage/nvme",
    "minix/drivers/storage/virtio_blk",
    "minix/fs/ext2", "minix/fs/isofs", "minix/fs/procfs", "minix/fs/ufs",
    "minix/servers/input", "minix/usr.bin/grep", "usr.sbin/pwd_mkdb",
    "external/bsd/ufs/lib/libufs", "external/bsd/ufs/sbin/fsck_ffs",
]

# With cttyline=0, the kernel writes its messages on the first serial line
# and TTY does not use the line. The boot check needs this, because it
# runs without TTY. The init check needs TTY on the line for /dev/console.
CONSOLE_ARGS = "rootdevname=c0d0p0 console=tty00 consdev=com0"
BOOTCHECK_ARGS = CONSOLE_ARGS + " cttyline=0"


def obj(cfg: Config) -> Path:
    return cfg.state / "obj.amd64"




def kernel(cfg: Config) -> Path:
    """The kernel as an ELF32 file with the physical addresses (QEMU -kernel)."""
    return obj(cfg) / "minix" / "kernel" / "kernel32"


def bootcheck(cfg: Config) -> Path:
    return obj(cfg) / "harness" / "bootcheck"


def initcheck(cfg: Config) -> Path:
    return obj(cfg) / "harness" / "initcheck"


def modules(cfg: Config) -> list[Path]:
    """The boot modules, with the init check as the init module."""
    paths = [obj(cfg) / m for m in MODULES]
    paths[INIT_MODULE] = initcheck(cfg)
    return paths


def build_amd64(cfg: Config) -> None:
    """Build the toolchain (once), the libraries, the kernel, the boot modules
    and the check programs."""
    log = cfg.state / "build-amd64.log"
    log.unlink(missing_ok=True)
    print(f"mxh: building the amd64 kernel with {cfg.jobs} jobs (log: {log})")
    env = build.prepare(cfg, obj(cfg), "amd64")
    tooldir = build.tool_dir(obj(cfg))
    if not (tooldir / "bin" / "nbmake-amd64").exists():
        build.run_in_container(cfg, ["sh", "build.sh", "-j", str(cfg.jobs), "-m", "amd64",
                                     "-O", str(obj(cfg)), "-T", str(tooldir), "-U", "-u",
                                     "makewrapper"], env, log)
    tools = tooldir / "bin"
    make = f"{tools}/nbmake-amd64"
    destdir = obj(cfg) / "destdir.amd64"
    jobs = f"-j {cfg.jobs}"
    cc = f"{tools}/x86_64-elf64-minix-clang --sysroot={destdir} -O2 -Wall -Werror -static"
    programs = [str(Path(m).parent) for m in MODULES if not m.startswith("minix/drivers/storage/memory")]
    steps = [
        f"{make} do-tools-dist",
        # Directories that are not ported fail. The steps that follow fail
        # if a header that they need is missing.
        f"{{ {make} -k {jobs} obj >/dev/null 2>&1 || true; }}",
        f"{{ {make} -k {jobs} includes >/dev/null 2>&1 || true; }}",
        *(f"(cd {d} && {make} {jobs} dependall && {make} install)" for d in LIBS),
        f"(cd minix/kernel && {make} {jobs} dependall)",
        *(f"(cd {d} && {make} {jobs} dependall)" for d in programs + RAMDISK_PROGRAMS),
        f"(cd minix/drivers/storage/ramdisk && {make} image)",
        f"(cd minix/drivers/storage/memory && {make} {jobs} dependall)",
        f"mkdir -p {bootcheck(cfg).parent}",
        f"{cc} -D_MINIX_SYSTEM -D_SYSTEM -nodefaultlibs -o {bootcheck(cfg)}"
        f" harness/guest/amd64/bootcheck.c -lsys -lminc",
        f"{cc} -D_MINIX_SYSTEM -o {initcheck(cfg)} harness/guest/amd64/initcheck.c",
    ]
    build.run_in_container(cfg, ["sh", "-ec", " && ".join(steps)], env, log)
    print(f"mxh: amd64 kernel {kernel(cfg)}")


def boot(cfg: Config, log, mods: list[Path], args: str, wait_for: str,
         timeout: float = 120, boot_kernel: Path | None = None,
         extra: list[str] | None = None) -> str:
    """Boot the amd64 kernel with the boot modules mods. Return the console
    text when it contains wait_for, or when the time is out.

    boot_kernel replaces the kernel of the checks build. extra gives more
    QEMU arguments, for example a disk.

    The kernel cannot power off QEMU without ACPI, so the harness stops
    QEMU. It waits a short time after wait_for to see a fault that follows.
    """
    boot_kernel = boot_kernel or kernel(cfg)
    for path in (boot_kernel, *mods):
        if not path.exists():
            raise HarnessError(f"{path} is missing: run 'mxh build --arch amd64 --checks-only'")
    cmd = ["qemu-system-x86_64", "-machine", "pc", "-accel", "kvm" if kvm_available() else "tcg",
           "-cpu", "host" if kvm_available() else "max", "-m", "512", "-display", "none",
           "-no-reboot", "-serial", "stdio", "-kernel", str(boot_kernel),
           "-initrd", ",".join(str(m) for m in mods), "-append", args, *(extra or [])]
    log(f"# {' '.join(cmd)}\n")
    console = ""
    with subprocess.Popen(qemu.command(cmd), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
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
