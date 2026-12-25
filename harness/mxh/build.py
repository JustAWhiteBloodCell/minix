"""Build MINIX in a container and keep each result as a build snapshot.

A build snapshot is a directory below <state>/builds that holds everything a
node needs to boot: the disk image, the kernel and the boot modules. Nodes
refer to a snapshot, so a new build does not change a node that runs.
"""

import contextlib
import datetime
import hashlib
import json
import os
import shutil
import signal
import struct
import subprocess
import sys
import tarfile
import tempfile
import threading
import urllib.parse
import uuid
from pathlib import Path

from . import cache, esp, prebuilt, services
from .config import Config, HarnessError

DISK_IMAGE = "disk.img"
MANIFEST = "manifest.json"
LATEST = "latest"


def container_tag(cfg: Config, directory: Path | None = None) -> str:
    """Return the tag of the container of the Containerfile in directory
    (default: the main build container). It changes when the Containerfile
    changes, and for a container other than the main one, also when a
    different file of directory (the context of podman build) changes."""
    if directory is None:
        if "MXH_CONTAINER" in os.environ:
            return os.environ["MXH_CONTAINER"]
        directory = cfg.containerfile_dir
    digest = hashlib.sha256((directory / "Containerfile").read_bytes())
    if directory != cfg.containerfile_dir:
        for path in sorted(directory.iterdir()):
            if path.is_file() and path.name != "Containerfile":
                digest.update(path.name.encode() + b"\0" + path.read_bytes())
    name = "mxh-build" if directory == cfg.containerfile_dir else f"mxh-{directory.name}"
    return f"localhost/{name}:" + digest.hexdigest()[:12]


def ensure_container(cfg: Config, directory: Path | None = None) -> str:
    tag = container_tag(cfg, directory)
    if subprocess.run(["podman", "image", "exists", tag]).returncode != 0:
        print(f"mxh: making build container {tag}")
        _check(subprocess.run(["podman", "build", "-t", tag,
                               str(directory or cfg.containerfile_dir)]))
    return tag


def _check(result: subprocess.CompletedProcess) -> None:
    if result.returncode != 0:
        cmd = result.args[0] if isinstance(result.args, list) else result.args
        raise HarnessError(f"{cmd} failed with status {result.returncode}")


def git(cfg: Config, *args: str) -> str:
    out = subprocess.run(["git", "-C", str(cfg.repo), *args], capture_output=True, text=True)
    return out.stdout.strip() if out.returncode == 0 else ""


def run_in_container(cfg: Config, command: list[str], env: dict[str, str],
                     log: Path | None = None, mounts: dict[Path, str] | None = None,
                     workdir: str | None = None,
                     containerfile_dir: Path | None = None) -> None:
    """Run a command in the build container, with the source tree at its host path.

    If log is given, write the output to the log and to the terminal. mounts
    gives more host directories and their paths in the container, and
    workdir the directory where the command starts (default: the source tree).
    containerfile_dir selects a different container (default: the main build
    container).
    """
    tag = ensure_container(cfg, containerfile_dir)
    cfg.state.mkdir(parents=True, exist_ok=True)
    cfg.cache.mkdir(parents=True, exist_ok=True)
    same_path = [cfg.repo, cfg.state, cfg.cache]
    # A git worktree keeps its object store outside the worktree.
    common = git(cfg, "rev-parse", "--path-format=absolute", "--git-common-dir")
    if common:
        same_path.append(Path(common))
    cmd = ["podman", "run", "--rm", "--userns=keep-id",
           "--security-opt", "label=disable", "-w", workdir or str(cfg.repo)]
    for path in dict.fromkeys(same_path):
        cmd += ["-v", f"{path}:{path}"]
    for path, target in (mounts or {}).items():
        cmd += ["-v", f"{path}:{target}"]
    for key, value in env.items():
        cmd += ["-e", f"{key}={value}"]
    # The end of podman (the client) does not stop the container.
    name = f"mxh-{os.getpid()}-{uuid.uuid4().hex[:8]}"
    # Test nodes and the work of the user go before a build.
    cmd += ["--name", name, tag, "nice", "-n", "10", *command]
    with _stop_container(name):
        if log is None:
            _check(subprocess.run(cmd))
            return
        with open(log, "ab") as logfile, subprocess.Popen(
                cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
            for line in proc.stdout:
                logfile.write(line)
                sys.stdout.buffer.write(line)
                sys.stdout.flush()
        _check(subprocess.CompletedProcess(cmd, proc.returncode))


@contextlib.contextmanager
def _stop_container(name: str):
    """Remove the container if the harness ends before its command: a build
    that nobody waits for must not use the CPUs. SIGTERM (for example from
    timeout(1)) ends the harness in the same way as Ctrl+C."""
    def terminate(signum, frame):
        raise SystemExit(128 + signum)

    main = threading.current_thread() is threading.main_thread()
    old = signal.signal(signal.SIGTERM, terminate) if main else None
    try:
        yield
    except HarnessError:
        raise  # the command ended
    except BaseException:
        subprocess.run(["podman", "rm", "-f", "-t", "0", "-i", name], capture_output=True)
        raise
    finally:
        if main:
            signal.signal(signal.SIGTERM, old)


XSRC_URL = "https://github.com/Stichting-MINIX-Research-Foundation/xsrc.git"
XSRC_BRANCH = "3.4.0"


XSRC_PATCHES = Path(__file__).resolve().parent.parent / "build" / "xsrc-patches"


def fetch_xsrc(cfg: Config) -> None:
    """Clone the X11 source tree, if it is not there, and apply the patches
    of MINIX-CS to it."""
    if not cfg.xsrc.is_dir():
        print(f"mxh: cloning the X11 sources to {cfg.xsrc}")
        _check(subprocess.run(["git", "clone", "--depth", "1", "-b", XSRC_BRANCH,
                               XSRC_URL, str(cfg.xsrc)]))
    patches = sorted(XSRC_PATCHES.glob("*.patch"))
    git = ["git", "-C", str(cfg.xsrc)]

    def applies(patch: Path, *flags: str) -> bool:
        return subprocess.run(git + ["apply", "--check", *flags, str(patch)],
                              capture_output=True).returncode == 0

    # A patch that applies in reverse is already in the tree. A patch that
    # applies in neither direction changed after an earlier build: then
    # restore the files of all patches and apply all of them again.
    if any(not applies(p, "--reverse") and not applies(p) for p in patches):
        files = set()
        for patch in patches:
            out = subprocess.run(git + ["apply", "--numstat", str(patch)],
                                 capture_output=True, text=True, check=True).stdout
            files.update(line.split("\t")[2] for line in out.splitlines())
        print("mxh: a patch changed; restoring the patched X11 sources")
        _check(subprocess.run(git + ["checkout", "--", *sorted(files)]))
    for patch in patches:
        if applies(patch, "--reverse"):
            continue
        print(f"mxh: applying {patch.name} to the X11 sources")
        _check(subprocess.run(git + ["apply", str(patch)]))


# The SMP build: the kernel and the servers with CONFIG_SMP, for this number
# of CPUs at most.
SMP_MAX_CPUS = 8


def obj_dir(cfg: Config, arch: str, smp: bool = False) -> Path:
    """The object directory of the build for arch (i386 or amd64).

    CONFIG_SMP goes into the CPPFLAGS of all programs, and an incremental
    build does not compile a file again when only its flags change. Thus the
    SMP build has its own object directory.
    """
    if smp:
        return cfg.state / f"obj.{arch}-smp"
    return cfg.obj if arch == "i386" else cfg.state / f"obj.{arch}"


def tool_dir(obj: Path) -> Path:
    """The directory of the build tools (cross compiler, nbmake) in obj.

    build.sh names the directory after the host system (uname -s, -r and
    -m), and the build container has the kernel of the host. Thus each
    update of the host kernel gives a new name: build.sh then builds the
    tools again, and the image scripts do not find them. The harness keeps
    the directory that the first build made, and gives it to build.sh
    (-T) and to the image scripts (CROSS_TOOLS).
    """
    found = sorted(obj.glob("tooldir.*"), key=lambda p: p.stat().st_mtime)
    return found[-1] if found else obj / "tooldir"


def tool_env(obj: Path) -> dict[str, str]:
    """The environment of the image scripts for the tools of tool_dir(obj)."""
    tools = tool_dir(obj)
    return {"BUILDVARS": f"-T {tools}", "CROSS_TOOLS": str(tools / "bin")}


# The prefix of the names of the cross tools.
TRIPLETS = {"i386": "i586-elf32-minix-", "amd64": "x86_64-elf64-minix-"}


def prepare(cfg: Config, obj: Path, arch: str) -> dict[str, str]:
    """Get from the build cache what a build in obj can use: the tools and the
    source archives. Return the environment of the build. Call this before
    tool_env(): the tools can be in a new directory."""
    container = ensure_container(cfg)
    env = {}
    if cache.ensure_tools(cfg, run_in_container, container, obj, arch):
        env["MKTOOLS"] = "no"
    if (tool_dir(obj) / "bin" / f"{TRIPLETS[arch]}clang").is_file():
        env.update(cache.compiler_env(cfg, container, obj, tool_dir(obj), TRIPLETS[arch]))
    cache.restore_distfiles(cfg, cfg.repo)
    return env


def flavor(arch: str, smp: bool = False) -> str:
    """The suffix of the snapshot names of a build: '', '-amd64', '-smp', ..."""
    return ("" if arch == "i386" else f"-{arch}") + ("-smp" if smp else "")


def latest_name(arch: str, smp: bool = False) -> str:
    """The name of the link to the latest snapshot of arch."""
    return f"{LATEST}{flavor(arch, smp)}"


def zfs_env(cfg: Config, obj: Path, arch: str, zfs: bool) -> dict[str, str]:
    """The variables of the build that leave out ZFS if zfs is false.

    bsd.own.mk takes MKZFS from the environment. An earlier build with ZFS put
    files into DESTDIR, which the set lists do not have with MKZFS=no: the build
    would stop at them. The objects stay for the next build with ZFS.
    """
    if zfs:
        return {}
    dest = obj / f"destdir.{arch}"
    for path in cfg.repo.glob("distrib/sets/lists/minix-*/*"):
        for line in path.read_text().splitlines():
            words = line.split()
            if len(words) == 3 and "zfs" in words[2].split(","):
                (dest / words[0]).unlink(missing_ok=True)
    return {"MKZFS": "no"}


# The record of the last complete build of an object directory: the commit of
# the sources, and what the build has. The images for people take their names
# from it (images.py).
RECORD = "build.json"


def drop_x11(obj: Path, arch: str) -> None:
    """Remove the system root (destdir) in obj if it has the files of X11,
    and the X11 sets.

    A build without X11 then installs all files again. The files of X11 are
    in no set of such a build, and the check of the sets (checkflist) stops
    at each file that is in no set. build.sh does not remove the sets that it
    does not make: the images and minix-install would offer the X11 sets of
    an earlier build.
    """
    destdir = obj / f"destdir.{arch}"
    if (destdir / "usr" / "X11R7").is_dir():
        print("mxh: the last build had X11: installing the system again without it")
        shutil.rmtree(destdir)
    for path in (obj / "releasedir" / arch / "binary" / "sets").glob("x*.tgz"):
        path.unlink()


def start_record(cfg: Config, obj: Path, x11: bool, arch: str) -> dict:
    """Prepare obj for a new build: remove the record of the last build, and
    what the new one must not contain. Return the record of the new build."""
    if not x11:
        drop_x11(obj, arch)
    (obj / RECORD).unlink(missing_ok=True)
    return {"revision": git(cfg, "rev-parse", "HEAD"), "x11": x11,
            "dirty": bool(git(cfg, "status", "--porcelain", "--untracked-files=no"))}


def build(cfg: Config, image_only: bool = False, x11: bool = False,
          arch: str = "i386", smp: bool = False, full: bool = False,
          zfs: bool = True) -> Path:
    """Build MINIX incrementally, make the disk image and keep it as a snapshot.

    With x11, also build X11 from cfg.xsrc and put the X sets in the image.
    With smp, build the kernel and the servers for SMP (CONFIG_SMP).
    If only the kernel and the services changed, the build goes only to their
    directories (see services.py). With full, it always goes to all.
    Without zfs, leave out OpenZFS: its programs and the service.
    """
    obj = obj_dir(cfg, arch, smp)
    scratch_img = scratch_image(obj, arch)
    cached = {} if image_only else prepare(cfg, obj, arch)
    env = build_env(cfg, obj, arch, smp, cached)
    if not image_only:
        env.update(zfs_env(cfg, obj, arch, zfs))
    log = cfg.state / f"build{flavor(arch, smp)}.log"
    log.unlink(missing_ok=True)
    print(f"mxh: building MINIX with {cfg.jobs} jobs (log: {log})")
    options = []
    if x11:
        fetch_xsrc(cfg)
        options = ["-x", "-X", str(cfg.xsrc)]
    image = ["bash", "releasetools/x86_hdimage.sh", *options]
    if image_only:
        run_in_container(cfg, image, {**env, "CREATE_IMAGE_ONLY": "1"}, log)
        return snapshot(cfg, scratch_img, arch, smp)
    record = start_record(cfg, obj, x11, arch)
    sources = cache.source_tree(cfg)
    flags = {"arch": arch, "smp": smp, "zfs": zfs, "container": container_tag(cfg),
             "x11": cache.source_tree(cfg, cfg.xsrc) if x11 else None}
    reason = "--full" if full else services.full_build_needed(cfg, obj, flags, sources)
    if reason:
        print(f"mxh: complete build: {reason}")
        services.forget(obj)
        run_in_container(cfg, image, env, log)
        services.remember(cfg, obj, flags, sources)
    else:
        print("mxh: building only the kernel and the services: nothing else changed")
        run_in_container(cfg, ["bash", "-ec", services.commands(obj, arch, cfg.jobs)], env, log)
        run_in_container(cfg, image, {**env, "CREATE_IMAGE_ONLY": "1"}, log)
    (obj / RECORD).write_text(json.dumps(record) + "\n")
    cache.save_distfiles(cfg, cfg.repo)
    return snapshot(cfg, scratch_img, arch, smp)


def prebuilt_build(cfg: Config, url: str, x11: bool = False, arch: str = "i386",
                   smp: bool = False) -> Path:
    """Build MINIX from the packages of a published release (prebuilt.py):
    install them as the destination directory, build the kernel, the services
    and the programs of the boot RAM disk, and make the image. If the changes
    after the release need more, or the tools are not in the cache, make a
    complete build. The releases have ZFS."""
    release, release_record = prebuilt.find_release(cfg, url, arch, smp, x11)
    print(f"mxh: release {release} of {release_record['revision'][:12]}")
    reason = prebuilt.full_build_reason(cfg, release_record["revision"])
    obj = obj_dir(cfg, arch, smp)
    cached = {} if reason else prepare(cfg, obj, arch)
    if not reason and "MKTOOLS" not in cached:
        reason = "the tools are not in the build cache"
    if reason:
        print(f"mxh: complete build: {reason}")
        return build(cfg, x11=x11, arch=arch, smp=smp, full=True)
    env = {**build_env(cfg, obj, arch, smp, cached), **zfs_env(cfg, obj, arch, True)}
    log = cfg.state / f"build{flavor(arch, smp)}.log"
    log.unlink(missing_ok=True)
    print(f"mxh: building the kernel and the services on the packages (log: {log})")
    options = []
    if x11:
        fetch_xsrc(cfg)
        options = ["-x", "-X", str(cfg.xsrc)]
    services.forget(obj)
    record = start_record(cfg, obj, x11, arch)
    prebuilt.prepare_destdir(cfg, obj, arch, smp, release)
    # build.sh makes the make command of obj (nbmake-ARCH): the build cache
    # does not have it.
    run_in_container(cfg, ["sh", "build.sh", "-j", str(cfg.jobs), "-m", arch, "-O", str(obj),
                           "-D", str(obj / f"destdir.{arch}"), "-T", str(tool_dir(obj)),
                           *options, "-U", "-u", "makewrapper"], env, log)
    run_in_container(cfg, ["bash", "-ec", services.commands(obj, arch, cfg.jobs,
                                                           prebuilt=True)], env, log)
    run_in_container(cfg, ["bash", "releasetools/x86_hdimage.sh", *options],
                     {**env, "CREATE_IMAGE_ONLY": "1"}, log)
    (obj / RECORD).write_text(json.dumps(record) + "\n")
    return snapshot(cfg, scratch_image(obj, arch), arch, smp)


def scratch_image(obj: Path, arch: str) -> Path:
    return obj / ("minix_x86.img" if arch == "i386" else f"minix_{arch}.img")


def build_env(cfg: Config, obj: Path, arch: str, smp: bool, cached: dict) -> dict[str, str]:
    """The environment of a build in obj. cached is the result of prepare()."""
    env = {"OBJ": str(obj), "JOBS": str(cfg.jobs), "IMG": str(scratch_image(obj, arch)),
           # The image build copies this file to /usr/etc/rc.local.
           "RC": str(cfg.guest_dir / "rc.local"), **cached, **tool_env(obj)}
    if arch == "amd64":
        env.update(ARCH="amd64", TOOLCHAIN_TRIPLET=TRIPLETS[arch])
    if smp:
        # bsd.own.mk takes these variables from the environment.
        env.update(CONFIG_SMP="yes", CONFIG_MAX_CPUS=str(SMP_MAX_CPUS))
    # Equal sources give equal files (packages.py): the system has the date of
    # the commit, not of the build.
    env.update(SOURCE_DATE_EPOCH=git(cfg, "log", "-1", "--format=%ct"), MKARZERO="yes")
    # The disk image goes to a node, not to a mirror: a fast compression.
    env["SETS_GZIP"] = "-1n"
    return env


# The directories where usb_image() looks for the modules of GRUB for BIOS
# (the package grub-pc-bin). The package does not need to be installed:
#   apt-get download grub-pc-bin && dpkg-deb -x grub-pc-bin_*.deb .mxh/grub/root
GRUB_PC_DIRS = ("usr/lib/grub/i386-pc",)


def grub_pc_dir(cfg: Config) -> Path:
    """The directory of the GRUB modules for BIOS (i386-pc)."""
    candidates = [Path(os.environ["MXH_GRUB_PC_DIR"])] if "MXH_GRUB_PC_DIR" in os.environ else []
    candidates += [cfg.state / "grub" / "root" / d for d in GRUB_PC_DIRS]
    candidates += [Path("/") / d for d in GRUB_PC_DIRS]
    for path in candidates:
        if (path / "boot.img").is_file() and (path / "multiboot.mod").is_file():
            return path
    raise HarnessError("no GRUB for BIOS: unpack the package grub-pc-bin to "
                       f"{cfg.state / 'grub' / 'root'} (apt-get download grub-pc-bin; "
                       "dpkg-deb -x grub-pc-bin_*.deb DIR), or set MXH_GRUB_PC_DIR")


# The directory with the modules of GRUB for UEFI (the package
# grub-efi-amd64-bin), below the same directories as GRUB_PC_DIRS.
GRUB_EFI_DIR = "usr/lib/grub/x86_64-efi"


def grub_efi_dir(cfg: Config) -> Path:
    """The directory of the GRUB modules for UEFI (x86_64-efi)."""
    candidates = [Path(os.environ["MXH_GRUB_EFI_DIR"])] if "MXH_GRUB_EFI_DIR" in os.environ else []
    candidates += [cfg.state / "grub" / "root" / GRUB_EFI_DIR, Path("/") / GRUB_EFI_DIR]
    for path in candidates:
        if (path / "multiboot2.mod").is_file():
            return path
    raise HarnessError("no GRUB for UEFI: unpack the package grub-efi-amd64-bin to "
                       f"{cfg.state / 'grub' / 'root'} (apt-get download grub-efi-amd64-bin; "
                       "dpkg-deb -x grub-efi-amd64-bin_*.deb DIR), or set MXH_GRUB_EFI_DIR")


# The modules of GRUB for UEFI. All of them are in the program BOOTX64.EFI:
# no other file of GRUB for UEFI is necessary, only grub.cfg.
EFI_MODULES = ["part_msdos", "part_gpt", "fat", "iso9660", "ext2", "minix3", "ufs2",
               "normal", "configfile", "minicmd", "echo", "ls", "cat", "help", "test",
               "sleep", "halt", "reboot", "regexp", "search", "search_fs_file", "chain",
               "serial", "terminal", "efi_gop", "gfxterm", "lsefimmap", "multiboot2", "boot"]
# The size of an EFI system partition on a disk, in MiB. minix-install.sh has
# the same number (ESP_MB).
ESP_MB = 256


def esp_image(cfg: Config, image: Path, prefix: str, size_mb: int = ESP_MB,
              early: str | None = None) -> None:
    """Make the EFI system partition 'image' with GRUB for UEFI (esp.image()).

    prefix is the directory of grub.cfg for GRUB. A prefix without a disk
    name is on the disk that the firmware started. early has GRUB commands
    that run first.
    """
    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        program = Path(tmp) / "grub.efi"
        cmd = ["grub-mkimage", "-O", "x86_64-efi", "-d", str(grub_efi_dir(cfg)),
               "-p", prefix, "-o", str(program)]
        if early is not None:
            config = Path(tmp) / "early.cfg"
            config.write_text(early)
            cmd += ["-c", str(config)]
        subprocess.run([*cmd, *EFI_MODULES], check=True)
        image.write_bytes(esp.image(size_mb, program.read_bytes()))


def grub_core(core_img: bytes) -> bytes:
    """Return a GRUB core image that boot.img can load from sector 1 of a disk.

    boot.img loads the first sector of the core image. The blocklist in that
    sector gives the other sectors: here, the sectors that follow it. The
    result is a number of full sectors.
    """
    sectors = -(-len(core_img) // 512)
    core = bytearray(core_img.ljust(sectors * 512, b"\0"))
    segment = struct.unpack_from("<H", core, DISKBOOT_BLOCKLIST + 10)[0]
    struct.pack_into("<QHH", core, DISKBOOT_BLOCKLIST, 2, sectors - 1, segment)
    return bytes(core)


# The GRUB modules in the core image that minix-install writes: the minimum
# to read the boot partition of the disk.
INSTALLER_CORE_MODULES = ["biosdisk", "part_msdos", "ext2"]


def installer_grub(cfg: Config, arch: str, dest: Path) -> Path:
    """Make the GRUB files for minix-install(8) in dest, and return dest.

    boot.img goes to the MBR and core.img to the sectors that follow it. The
    modules (i386-pc) go to the boot partition. On amd64, esp.img goes to the
    EFI system partition. The prefix of the core image
    has no disk name: GRUB then uses the disk that the BIOS started. Thus
    the disk can have a different BIOS number after the installation.
    """
    pc_dir = grub_pc_dir(cfg)
    shutil.rmtree(dest, ignore_errors=True)
    copy_grub_modules(pc_dir, dest / "i386-pc")
    shutil.copy2(pc_dir / "boot.img", dest / "boot.img")
    core = dest / "core.img"
    subprocess.run(["grub-mkimage", "-O", "i386-pc", "-d", str(pc_dir),
                    "-p", "(,msdos1)/grub", "-o", str(core),
                    *INSTALLER_CORE_MODULES], check=True)
    core.write_bytes(grub_core(core.read_bytes()))
    if arch == "amd64":
        esp_image(cfg, dest / "esp.img", "(,msdos1)/grub")
    return dest


def copy_grub_modules(pc_dir: Path, dest: Path) -> None:
    """Copy the GRUB modules and their lists to the new directory dest."""
    shutil.copytree(pc_dir, dest,
                    ignore=lambda d, names: [n for n in names
                                             if not n.endswith((".mod", ".lst"))])


# The default sets of releasetools/x86_usbimage_grub.sh.
USB_SETS = "minix-base minix-comp"


def image_packages(cfg: Config, arch: str, smp: bool, names: list[str]) -> list[str]:
    from . import packages
    return packages.image_packages(cfg, arch, smp, names)


def package_root(cfg: Config, arch: str, smp: bool, dest: Path,
                 names: list[str] | None = None) -> Path:
    """Install packages of the last build into dest for an image (PKG_ROOT
    of releasetools/image.functions): all packages, or names and the
    packages that they need. 'mxh build packages' makes the packages."""
    from . import packages
    print(f"mxh: installing {'the' if names else 'all'} packages into {dest}")
    return packages.install_root(cfg, arch, smp, dest, names)


def usb_files(cfg: Config, arch: str = "i386", smp: bool = False,
              x11: bool = False, sets: str | None = None,
              overlay: Path | None = None,
              from_packages: bool = False) -> tuple[Path, Path]:
    """Make the boot files of the root file system in RAM from the last build.

    releasetools/x86_usbimage_grub.sh puts the root file system into the
    RAM disk of the memory driver, and writes the kernel, the boot modules
    (boot/minix) and a GRUB configuration (boot/grub). Return the
    directory of the files and the log.

    sets gives the distribution sets of the root file system. GRUB loads
    the RAM disk below 4 GB in one piece: on some computers a large RAM
    disk does not fit ("error: out of memory"). Fewer sets make it smaller.

    overlay is a directory whose files go into the root file system. The
    build container sees only the checkout and the state directory, thus a
    copy of the overlay goes to the state directory first.

    The root file system also has the files that minix-install(8) puts on a
    disk (installer_grub()). It does not have the rc.local of the harness
    agent: a real computer must not have a root shell on a serial port, and
    minix-install copies the root file system to the disk.

    With from_packages, the files come from the packages that have the
    files of the sets, and the packages that they need (package_root()). The
    system then has the database of pkg: minix-install copies it, thus pkg
    can update the installed system.
    """
    obj = obj_dir(cfg, arch, smp)
    usb_dir = obj / "usb"
    env = {"OBJ": str(obj), "JOBS": str(cfg.jobs), "USB_DIR": str(usb_dir),
           "RC": "/nonexistent", **tool_env(obj),
           "GRUB_DIR": str(installer_grub(cfg, arch, obj / "usb-grub"))}
    if arch == "amd64":
        env.update(ARCH="amd64", TOOLCHAIN_TRIPLET=TRIPLETS[arch])
    if smp:
        env.update(CONFIG_SMP="yes", CONFIG_MAX_CPUS=str(SMP_MAX_CPUS))
    if x11:
        env["SETS"] = "minix-base minix-comp xbase xcomp xetc xfont xserver"
    if sets:
        env["SETS"] = sets
    if from_packages:
        names = image_packages(cfg, arch, smp, (env.get("SETS") or USB_SETS).split())
        env["PKG_ROOT"] = str(package_root(cfg, arch, smp, obj / "pkg-root-usb", names))
    if overlay:
        if not overlay.is_dir():
            raise HarnessError(f"no overlay directory {overlay}")
        copy = cfg.state / "usb-overlay"
        shutil.rmtree(copy, ignore_errors=True)
        shutil.copytree(overlay, copy, symlinks=True)
        env["USB_OVERLAY"] = str(copy)
    log = cfg.state / f"usb{flavor(arch, smp)}.log"
    log.unlink(missing_ok=True)
    print(f"mxh: making the USB files (log: {log})")
    try:
        run_in_container(cfg, ["bash", "releasetools/x86_usbimage_grub.sh"], env, log)
    finally:
        if overlay:
            shutil.rmtree(env["USB_OVERLAY"], ignore_errors=True)
    return usb_dir, log


# The sets that the image has already, or that are not for an installed system.
NOT_INSTALL_SETS = {"minix-base", "minix-kernel", "minix-tests", "tests"}


def install_sets(cfg: Config, arch: str, smp: bool, dest: Path) -> None:
    """Put the sets that minix-install(8) can add in dest, with their INDEX:
    a line with the name, the unpacked size in KB and the SHA512 of each."""
    source = obj_dir(cfg, arch, smp) / "releasedir" / arch / "binary" / "sets"
    shutil.rmtree(dest, ignore_errors=True)
    dest.mkdir(parents=True)
    index = []
    for path in sorted(source.glob("*.tgz")):
        name = path.name.removesuffix(".tgz")
        if name in NOT_INSTALL_SETS:
            continue
        shutil.copy2(path, dest / path.name)
        with tarfile.open(path) as tar:
            size = sum(member.size for member in tar)
        digest = hashlib.sha512(path.read_bytes()).hexdigest()
        index.append(f"{name} {-(-size // 1024)} {digest}\n")
    (dest / "INDEX").write_text("".join(index))


def install_packages(cfg: Config, arch: str, smp: bool, dest: Path) -> None:
    """Put the repository of the packages of the last build in dest, for
    minix-install(8) on a system from packages, with the file SETS: for each
    set that minix-install can add, a line with the name, the unpacked size
    in KB and the packages that have its files."""
    from . import packages
    shutil.rmtree(dest, ignore_errors=True)
    shutil.copytree(packages.repository(cfg, arch, smp), dest)
    (dest / packages.INDEX).unlink(missing_ok=True)
    source = obj_dir(cfg, arch, smp) / "releasedir" / arch / "binary" / "sets"
    lines = []
    for path in sorted(source.glob("*.tgz")):
        name = path.name.removesuffix(".tgz")
        if name in NOT_INSTALL_SETS:
            continue
        with tarfile.open(path) as tar:
            size = sum(member.size for member in tar)
        names = packages.image_packages(cfg, arch, smp, [name])
        lines.append(f"{name} {-(-size // 1024)} {' '.join(names)}\n")
    (dest / "SETS").write_text("".join(lines))


# The size of the EFI system partition of the USB image, in MiB, and the first
# commands of its GRUB: find the ISO file system of the USB stick or the CD.
USB_ESP_MB = 40
USB_EFI_EARLY = """search --file --set=root /boot/grub/minix-cs-usb
set prefix=($root)/boot/grub
"""


def usb_image(cfg: Config, arch: str = "i386", smp: bool = False,
              x11: bool = False, sets: str | None = None,
              overlay: Path | None = None, from_packages: bool = False) -> Path:
    """Make an image for a USB stick from the last build, and return its path.

    grub-mkrescue makes a hybrid image from the files of usb_files(): a
    BIOS boots it from a USB stick (dd) or from a CD. The amd64 image also
    has an EFI system partition after the ISO file system, which is the boot
    image of the CD for UEFI too.
    """
    usb_dir, log = usb_files(cfg, arch, smp, x11, sets, overlay, from_packages)
    if from_packages:
        install_packages(cfg, arch, smp, usb_dir / "packages")
    else:
        install_sets(cfg, arch, smp, usb_dir / "sets")
    out_dir = cfg.state / "usb"
    out_dir.mkdir(parents=True, exist_ok=True)
    image = out_dir / f"minix-cs{flavor(arch, smp)}.img"
    usb_iso(cfg, arch, smp, usb_dir, image, log)
    print(f"mxh: USB image {image} ({image.stat().st_size >> 20} MB)")
    return image


def usb_iso(cfg: Config, arch: str, smp: bool, tree: Path, image: Path, log: Path) -> None:
    """Make the hybrid image 'image' of the files in 'tree' with grub-mkrescue.

    A BIOS boots it from a USB stick or from a CD. On amd64 the image also
    has an EFI system partition after the ISO file system.
    """
    pc_dir = grub_pc_dir(cfg)
    efi = []
    if arch == "amd64":
        partition = obj_dir(cfg, arch, smp) / "usb-esp.img"
        esp_image(cfg, partition, "/boot/grub", USB_ESP_MB, USB_EFI_EARLY)
        with open(partition, "r+b") as f:
            f.truncate(USB_ESP_MB << 20)
        # Options of xorriso.
        efi = ["-append_partition", "2", "0xef", str(partition), "-eltorito-alt-boot",
               "-e", "--interval:appended_partition_2:all::", "-no-emul-boot"]
    with open(log, "a") as f:
        subprocess.run(["grub-mkrescue", "-d", str(pc_dir), "-o", str(image), str(tree), *efi],
                       check=True, stdout=f, stderr=subprocess.STDOUT)


# The layout of the writable disk image (qcow2_image()), in MiB. The first
# MiB holds the MBR and the core image of GRUB. Slots 1 to 3 of the MBR are
# root, /usr and /home, as in the disk image of the nodes, thus the MINIX
# names (c0d0p0 to c0d0p2) and /etc/fstab do not change. GRUB reads the kernel
# and the boot modules from /boot of the root file system. Slot 4 is the EFI
# system partition (ESP_MB).
QCOW2_GAP_SECTORS = 2048
QCOW2_SIZES_MB = {"root": 1024, "usr": 8192, "home": 4096}
QCOW2_GRUB_PREFIX = "(,msdos1)/boot/grub"
# The GRUB modules in the core image: the minimum to read the root file system.
# GRUB loads the other modules from /boot/grub/i386-pc.
QCOW2_CORE_MODULES = ["biosdisk", "part_msdos", "ufs2", "normal", "configfile",
                      "serial", "terminal"]
MBR_TABLE = 446
MBR_ENTRY = 16
# The blocklist of the first sector of the GRUB core image (diskboot.img):
# the start sector (8 bytes), the number of sectors (2 bytes), the segment.
DISKBOOT_BLOCKLIST = 512 - 12


def mbr_entries(image: Path) -> list[tuple[int, int, int]]:
    """Return the (type, first sector, sectors) of the four MBR slots."""
    with open(image, "rb") as f:
        mbr = f.read(512)
    if mbr[510:512] != b"\x55\xaa":
        raise HarnessError(f"{image}: no MBR signature")
    return [(mbr[MBR_TABLE + i * MBR_ENTRY + 4],
             *struct.unpack_from("<II", mbr, MBR_TABLE + i * MBR_ENTRY + 8))
            for i in range(4)]


def set_mbr_entry(image: Path, slot: int, ptype: int, start: int, sectors: int) -> None:
    """Write MBR slot 'slot' (0 to 3): not active, LBA only (CHS 1023/254/63)."""
    entry = bytes([0x00, 0xfe, 0xff, 0xff, ptype, 0xfe, 0xff, 0xff]) + \
        struct.pack("<II", start, sectors)
    with open(image, "r+b") as f:
        f.seek(MBR_TABLE + slot * MBR_ENTRY)
        f.write(entry)


def install_grub_mbr(image: Path, boot_img: bytes, core_img: bytes) -> None:
    """Put GRUB for BIOS on a disk image: boot.img in the MBR (the partition
    table stays) and the core image in the sectors after the MBR.

    This is the work of grub-bios-setup for a disk image file, which that
    tool does not do without a device.
    """
    core = grub_core(core_img)
    sectors = len(core) // 512
    first = min(start for ptype, start, size in mbr_entries(image) if ptype)
    if 1 + sectors > first:
        raise HarnessError(f"the GRUB core image ({sectors} sectors) does not fit "
                           f"before the first partition (sector {first})")
    with open(image, "r+b") as f:
        mbr = bytearray(f.read(512))
        mbr[0:MBR_TABLE - 6] = boot_img[0:MBR_TABLE - 6]  # to the disk signature
        f.seek(0)
        f.write(mbr)
        f.write(core)


# The GRUB menu entry of the writable disk image with the serial console,
# counted from 0 (releasetools/x86_hdimage.sh).
QCOW2_SERIAL_ENTRY = 3


def qcow2_image(cfg: Config, arch: str = "i386", smp: bool = False,
                x11: bool = False, sets: str | None = None,
                image_only: bool = False, from_packages: bool = False,
                zfs: bool = True) -> Path:
    """Build MINIX incrementally and make a writable disk image (qcow2) with
    GRUB for BIOS and (amd64) for UEFI, and return its path. With image_only,
    use the last build.

    releasetools/x86_hdimage.sh makes the UFS file systems root, /usr and
    /home of QCOW2_SIZES_MB after a gap of QCOW2_GAP_SECTORS, and puts the
    files of GRUB in /boot. This function adds the EFI system partition and
    the GRUB core image, then converts the image to qcow2. The image has no files of the harness (rc.local of the agent).

    With from_packages, the files come from all packages of 'mxh build
    packages' (package_root()), and the system has the database of pkg.
    """
    if from_packages and not image_only:
        raise HarnessError("--from-packages needs --image-only: the packages come "
                           "from the last build")
    pc_dir = grub_pc_dir(cfg)
    obj = obj_dir(cfg, arch, smp)
    if image_only and not (obj / "releasedir").is_dir():
        raise HarnessError(f"no build in {obj}: run 'mxh build qcow2' without --image-only")
    raw = obj / f"minix_{arch}_qcow2.img"
    sizes = {k: v << 20 for k, v in QCOW2_SIZES_MB.items()}
    cached = {} if image_only else prepare(cfg, obj, arch)
    grub = obj / "qcow2-grub"
    shutil.rmtree(grub, ignore_errors=True)
    copy_grub_modules(pc_dir, grub / "i386-pc")
    # A work directory of its own, without the rc.local of the harness agent.
    work = obj / "work-qcow2"
    shutil.rmtree(work, ignore_errors=True)
    env = {"OBJ": str(obj), "JOBS": str(cfg.jobs), "IMG": str(raw), **cached, **tool_env(obj),
           "WORK_DIR": str(work), "RC": "/nonexistent", "GRUB_DIR": str(grub),
           "CREATE_IMAGE_ONLY": "1" if image_only else "0",
           "BOOTXX_SECS": str(QCOW2_GAP_SECTORS),
           "ROOT_SIZE": str(sizes["root"] - QCOW2_GAP_SECTORS * 512),
           "USR_SIZE": str(sizes["usr"]), "HOME_SIZE": str(sizes["home"])}
    if arch == "amd64":
        env.update(ARCH="amd64", TOOLCHAIN_TRIPLET=TRIPLETS[arch])
    if smp:
        env.update(CONFIG_SMP="yes", CONFIG_MAX_CPUS=str(SMP_MAX_CPUS))
    if not image_only:
        env.update(zfs_env(cfg, obj, arch, zfs))
    if sets:
        env["SETS"] = sets
    if from_packages:
        env["PKG_ROOT"] = str(package_root(cfg, arch, smp, obj / "pkg-root-qcow2"))
    log = cfg.state / f"qcow2{flavor(arch, smp)}.log"
    log.unlink(missing_ok=True)
    options = []
    if x11:
        options = ["-x"]
        if not image_only:
            fetch_xsrc(cfg)
            options += ["-X", str(cfg.xsrc)]
    print(f"mxh: {'making' if image_only else 'building MINIX and'} the file systems "
          f"of the disk image (log: {log})")
    record = None if image_only else start_record(cfg, obj, x11, arch)
    run_in_container(cfg, ["bash", "releasetools/x86_hdimage.sh", *options], env, log)
    if record is not None:
        (obj / RECORD).write_text(json.dumps(record) + "\n")

    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        if arch == "amd64":
            partition = Path(tmp) / "esp.img"
            esp_image(cfg, partition, QCOW2_GRUB_PREFIX)
            end = max(start + size for ptype, start, size in mbr_entries(raw) if ptype)
            esp_start = -(-end // 2048) * 2048
            with open(raw, "r+b") as out:
                out.seek(esp_start * 512)
                out.write(partition.read_bytes())
                out.truncate((esp_start + ESP_MB * 2048) * 512)
            set_mbr_entry(raw, 3, 0xef, esp_start, ESP_MB * 2048)

        core = Path(tmp) / "core.img"
        subprocess.run(["grub-mkimage", "-O", "i386-pc", "-d", str(pc_dir),
                        "-p", QCOW2_GRUB_PREFIX, "-o", str(core),
                        *QCOW2_CORE_MODULES], check=True)
        install_grub_mbr(raw, (pc_dir / "boot.img").read_bytes(), core.read_bytes())

    out_dir = cfg.state / "qcow2"
    out_dir.mkdir(parents=True, exist_ok=True)
    image = out_dir / f"minix-cs{flavor(arch, smp)}.qcow2"
    # A new file: a QEMU that uses the old image (as a backing file) keeps it.
    new = image.with_suffix(".new")
    subprocess.run(["qemu-img", "convert", "-f", "raw", "-O", "qcow2", str(raw), str(new)],
                   check=True)
    new.replace(image)
    raw.unlink()
    print(f"mxh: disk image {image} ({image.stat().st_size >> 20} MB used, "
          f"{sum(sizes.values()) >> 30} GB disk)")
    return image


# The GRUB modules of the second stage of the network boot with a BIOS
# (grub.pxe).
NETBOOT_GRUB_MODULES = ["pxe", "http", "net", "multiboot", "normal", "configfile",
                        "echo", "test"]
# The size of the EFI system partition of the iPXE loader for UEFI, in MiB:
# the smallest FAT32 file system that esp.image() makes.
IPXE_ESP_MB = 64


def ipxe_image(cfg: Config, url: str, out_dir: Path) -> Path:
    """Build the iPXE loaders that run the boot script at url, and return the
    loader for a BIOS.

    The loaders are a USB disk image for a BIOS (ipxe.usb) and an EFI
    system partition for UEFI (ipxe-efi.img). They get an address with DHCP
    and run the boot script. The iPXE source tree is in the state directory
    (ipxe): a clone of the iPXE repository.
    """
    src = cfg.state / "ipxe"
    if not (src / "src" / "Makefile").is_file():
        raise HarnessError(
            f"no iPXE source tree in {src}: clone it first "
            f"(git clone --depth 1 https://github.com/ipxe/ipxe.git {src})")
    work = cfg.state / "netboot-work"
    work.mkdir(parents=True, exist_ok=True)
    out_dir.mkdir(parents=True, exist_ok=True)
    image, program = out_dir / "ipxe.usb", work / "ipxe.efi"
    log = cfg.state / "netboot.log"
    log.unlink(missing_ok=True)
    print(f"mxh: building the iPXE loaders (log: {log})")
    run_in_container(cfg, ["sh", str(cfg.repo / "harness" / "netboot" / "build-ipxe.sh"),
                           str(src), str(work), url, str(image), str(program)],
                     {"JOBS": str(cfg.jobs)}, log)
    # A disk with an MBR and one EFI system partition at 1 MiB, of its full
    # size: the firmware reads a partition only up to the end of the disk.
    disk = out_dir / "ipxe-efi.img"
    partition = esp.image(IPXE_ESP_MB, program.read_bytes())
    with open(disk, "wb") as f:
        f.truncate((1 + IPXE_ESP_MB) << 20)
        f.seek(510)
        f.write(b"\x55\xaa")
        f.seek(1 << 20)
        f.write(partition)
    set_mbr_entry(disk, 0, 0xef, 2048, IPXE_ESP_MB * 2048)
    return image


def netboot(cfg: Config, url: str, arch: str = "i386", smp: bool = False,
            x11: bool = False, sets: str | None = None,
            overlay: Path | None = None, out_dir: Path | None = None,
            from_packages: bool = False) -> Path:
    """Make the files of the network boot from the last build, and return their directory.

    The boot has two stages. iPXE (ipxe.usb or ipxe-efi.img, from a USB
    device) gets an address with DHCP and runs the boot script boot.ipxe.
    With a BIOS, the script starts GRUB grub.pxe, which uses the network of
    iPXE through PXE. GRUB gets grub.cfg, the menu of the USB image, and
    loads the kernel and the boot modules over HTTP.

    With UEFI, iPXE gives the image netboot.img to the firmware as a disk
    (HTTP SAN boot): it reads each block with an HTTP range request. The
    image is a USB image (usb_iso()) with the grub.cfg of the network boot;
    GRUB for UEFI starts from its EFI system partition. GRUB for UEFI cannot
    use the network of iPXE: it finds no route. The web server must give
    byte ranges (harness/mxh/httpserve.py).

    iPXE alone cannot load a large RAM disk on some computers: it keeps a
    copy of each file in a heap at the top of the largest memory block
    below 4 GB, and then copies the files to their multiboot addresses in
    the same block. Thus it needs two times the size of the files there.
    GRUB reads each file directly to its address.

    The directory (out_dir, by default netboot in the state directory) gets
    the kernel and the boot modules of usb_files(), grub.cfg, grub.pxe,
    netboot.img, boot.ipxe, ipxe.usb, ipxe-efi.img and the sets for
    minix-install(8). A web server on the host gives the directory at url.

    With from_packages, the root file system comes from the packages (as
    usb_files()), and the directory gets the repository "packages" of
    install_packages() in place of the sets.
    """
    parts = urllib.parse.urlsplit(url)
    if parts.scheme != "http" or not parts.hostname:
        raise HarnessError(f"the netboot URL must be http://HOST:PORT/, not {url}")
    server = f"{parts.hostname}:{parts.port or 80}"
    base = parts.path.rstrip("/")
    pc_dir = grub_pc_dir(cfg)
    usb_dir, usb_log = usb_files(cfg, arch, smp, x11, sets, overlay, from_packages)
    out_dir = out_dir or cfg.state / "netboot"
    out_dir.mkdir(parents=True, exist_ok=True)
    for old in out_dir.glob("mod*"):
        old.unlink()
    for f in sorted((usb_dir / "boot" / "minix").iterdir()):
        shutil.copy2(f, out_dir / f.name)
    menu = (usb_dir / "boot" / "grub" / "grub.cfg").read_text()
    menu = menu.replace("/boot/minix/", f"{base}/")
    # minix-install gets the sets or the packages from the web server.
    kind = "packages" if from_packages else "sets"
    option = f"bootramdisk=1 {kind}=http://{server}{base}/{kind}"
    menu = menu.replace("bootramdisk=1", option)
    (out_dir / "grub.cfg").write_text(menu)
    for old in ("sets", "packages"):
        shutil.rmtree(out_dir / old, ignore_errors=True)
    if from_packages:
        install_packages(cfg, arch, smp, out_dir / "packages")
    else:
        install_sets(cfg, arch, smp, out_dir / "sets")
    early = out_dir / "grub-early.cfg"
    early.write_text(f"set root=(http,{server})\nconfigfile {base}/grub.cfg\n")
    subprocess.run(["grub-mkimage", "-d", str(pc_dir), "-O", "i386-pc-pxe",
                    "-o", str(out_dir / "grub.pxe"), "-c", str(early),
                    "-p", f"(http,{server}){base}/", *NETBOOT_GRUB_MODULES], check=True)
    early.unlink()
    if arch == "amd64":
        # The image for UEFI: the files of the USB image, with the sets of
        # the web server for minix-install.
        with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
            tree = Path(tmp) / "tree"
            shutil.copytree(usb_dir, tree, copy_function=os.link,
                            ignore=lambda d, names: [n for n in ("sets", "packages")
                                                     if d == str(usb_dir) and n in names])
            menu = tree / "boot" / "grub" / "grub.cfg"
            text = menu.read_text().replace("bootramdisk=1", option)
            menu.unlink()
            menu.write_text(text)
            usb_iso(cfg, arch, smp, tree, out_dir / "netboot.img", usb_log)
    # The iPXE shell lets a person start the build of a different checkout
    # with the same loader: chain http://HOST:PORT/boot.ipxe.
    (out_dir / "boot.ipxe").write_text("\n".join([
        "#!ipxe",
        f"menu MINIX-CS {arch}{' SMP' if smp else ''}",
        "item grub GRUB menu of MINIX-CS",
        "item shell iPXE shell (for example: chain http://HOST:PORT/boot.ipxe)",
        "choose --default grub --timeout 5000 entry || goto grub",
        "goto ${entry}",
        ":grub",
        f"iseq ${{platform}} efi && sanboot --no-describe http://{server}{base}/netboot.img ||",
        "chain grub.pxe",
        "goto grub",
        ":shell",
        "echo Type: chain http://HOST:PORT/boot.ipxe",
        "shell",
        "goto grub",
        ""]))
    ipxe_image(cfg, f"http://{server}{base}/boot.ipxe", out_dir)
    size = sum(f.stat().st_size for f in out_dir.iterdir() if f.is_file())
    print(f"mxh: network boot files in {out_dir} ({size >> 20} MB)")
    return out_dir


def snapshot(cfg: Config, image: Path, arch: str = "i386", smp: bool = False) -> Path:
    """Copy the disk image, the kernel and the boot modules to a new build snapshot.

    The file "kernel" has the symbols for 'mxh inspect'. QEMU boots the file
    that the manifest gives as "boot_kernel": on amd64 that is kernel32, the
    kernel as an ELF32 file with the physical addresses.
    """
    obj = obj_dir(cfg, arch, smp)
    destdir = obj / f"destdir.{arch}"
    moddir = destdir / "boot" / "minix" / ".temp"
    if not image.is_file() or not (moddir / "kernel").is_file():
        raise HarnessError(f"build output is missing: {image} or {moddir}/kernel")

    rev = git(cfg, "rev-parse", "--short=12", "HEAD") or "unknown"
    dirty = bool(git(cfg, "status", "--porcelain", "--untracked-files=no"))
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    name = f"{stamp}-{rev}{flavor(arch, smp)}{'-dirty' if dirty else ''}"
    dest = cfg.builds / name
    dest.mkdir(parents=True)

    # A reflink copy is instant on file systems that support it.
    subprocess.run(["cp", "--reflink=auto", "--sparse=always", str(image), str(dest / DISK_IMAGE)],
                   check=True)
    modules = sorted(p.name for p in moddir.glob("mod*"))
    for item in ["kernel", *modules]:
        shutil.copy2(moddir / item, dest / item)
    boot_kernel = "kernel"
    if arch == "amd64":
        boot_kernel = "kernel32"
        shutil.copy2(obj / "minix" / "kernel" / "kernel32", dest / boot_kernel)
    # The services with symbols and debug information, for 'mxh inspect'.
    shutil.copytree(destdir / "service", dest / "service", symlinks=True)
    manifest = {"name": name, "git_rev": rev, "dirty": dirty, "arch": arch, "smp": smp,
                "created": datetime.datetime.now().isoformat(timespec="seconds"),
                "modules": modules, "boot_kernel": boot_kernel}
    (dest / MANIFEST).write_text(json.dumps(manifest, indent=2) + "\n")

    latest = cfg.builds / latest_name(arch, smp)
    latest.unlink(missing_ok=True)
    latest.symlink_to(name)
    print(f"mxh: build snapshot {name}")
    return dest


def resolve(cfg: Config, name: str | None) -> Path:
    """Return the snapshot directory for a name. No name means the latest snapshot."""
    path = cfg.builds / (name or LATEST)
    if not (path / MANIFEST).is_file():
        hint = "run 'mxh build' first" if name is None else "run 'mxh build list'"
        raise HarnessError(f"no build snapshot '{name or LATEST}': {hint}")
    return path.resolve()


def manifest(snapshot_dir: Path) -> dict:
    return json.loads((snapshot_dir / MANIFEST).read_text())


def list_snapshots(cfg: Config) -> list[dict]:
    if not cfg.builds.is_dir():
        return []
    return [manifest(p) for p in sorted(cfg.builds.iterdir())
            if not p.is_symlink() and (p / MANIFEST).is_file()]
