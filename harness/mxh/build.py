"""Build MINIX in a container and keep each result as a build snapshot.

A build snapshot is a directory below <state>/builds that holds everything a
node needs to boot: the disk image, the kernel and the boot modules. Nodes
refer to a snapshot, so a new build does not change a node that runs.
"""

import datetime
import hashlib
import json
import os
import shutil
import subprocess
import sys
import urllib.parse
from pathlib import Path

from .config import Config, HarnessError

DISK_IMAGE = "disk.img"
MANIFEST = "manifest.json"
LATEST = "latest"


def container_tag(cfg: Config) -> str:
    """Return the tag of the build container. It changes when the Containerfile changes."""
    if "MXH_CONTAINER" in os.environ:
        return os.environ["MXH_CONTAINER"]
    digest = hashlib.sha256((cfg.containerfile_dir / "Containerfile").read_bytes())
    return "localhost/mxh-build:" + digest.hexdigest()[:12]


def ensure_container(cfg: Config) -> str:
    tag = container_tag(cfg)
    if subprocess.run(["podman", "image", "exists", tag]).returncode != 0:
        print(f"mxh: making build container {tag}")
        _check(subprocess.run(["podman", "build", "-t", tag, str(cfg.containerfile_dir)]))
    return tag


def _check(result: subprocess.CompletedProcess) -> None:
    if result.returncode != 0:
        cmd = result.args[0] if isinstance(result.args, list) else result.args
        raise HarnessError(f"{cmd} failed with status {result.returncode}")


def git(cfg: Config, *args: str) -> str:
    out = subprocess.run(["git", "-C", str(cfg.repo), *args], capture_output=True, text=True)
    return out.stdout.strip() if out.returncode == 0 else ""


def run_in_container(cfg: Config, command: list[str], env: dict[str, str],
                     log: Path | None = None) -> None:
    """Run a command in the build container, with the source tree at its host path.

    If log is given, write the output to the log and to the terminal.
    """
    tag = ensure_container(cfg)
    cfg.state.mkdir(parents=True, exist_ok=True)
    mounts = [cfg.repo, cfg.state]
    # A git worktree keeps its object store outside the worktree.
    common = git(cfg, "rev-parse", "--path-format=absolute", "--git-common-dir")
    if common:
        mounts.append(Path(common))
    cmd = ["podman", "run", "--rm", "--userns=keep-id",
           "--security-opt", "label=disable", "-w", str(cfg.repo)]
    for path in dict.fromkeys(mounts):
        cmd += ["-v", f"{path}:{path}"]
    for key, value in env.items():
        cmd += ["-e", f"{key}={value}"]
    cmd += [tag, *command]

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
    for patch in sorted(XSRC_PATCHES.glob("*.patch")):
        git = ["git", "-C", str(cfg.xsrc), "apply"]
        # A patch that applies in reverse is already in the tree.
        if subprocess.run(git + ["--reverse", "--check", str(patch)],
                          capture_output=True).returncode == 0:
            continue
        print(f"mxh: applying {patch.name} to the X11 sources")
        _check(subprocess.run(git + [str(patch)]))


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


def flavor(arch: str, smp: bool = False) -> str:
    """The suffix of the snapshot names of a build: '', '-amd64', '-smp', ..."""
    return ("" if arch == "i386" else f"-{arch}") + ("-smp" if smp else "")


def latest_name(arch: str, smp: bool = False) -> str:
    """The name of the link to the latest snapshot of arch."""
    return f"{LATEST}{flavor(arch, smp)}"


def build(cfg: Config, image_only: bool = False, x11: bool = False,
          arch: str = "i386", smp: bool = False) -> Path:
    """Build MINIX incrementally, make the disk image and keep it as a snapshot.

    With x11, also build X11 from cfg.xsrc and put the X sets in the image.
    With smp, build the kernel and the servers for SMP (CONFIG_SMP).
    """
    obj = obj_dir(cfg, arch, smp)
    scratch_img = obj / ("minix_x86.img" if arch == "i386" else f"minix_{arch}.img")
    env = {"OBJ": str(obj), "JOBS": str(cfg.jobs), "IMG": str(scratch_img),
           # The image build copies this file to /usr/etc/rc.local.
           "RC": str(cfg.guest_dir / "rc.local")}
    env.update(tool_env(obj))
    if arch == "amd64":
        env.update(ARCH="amd64", TOOLCHAIN_TRIPLET="x86_64-elf64-minix-")
    if smp:
        # bsd.own.mk takes these variables from the environment.
        env.update(CONFIG_SMP="yes", CONFIG_MAX_CPUS=str(SMP_MAX_CPUS))
    if image_only:
        env["CREATE_IMAGE_ONLY"] = "1"
    log = cfg.state / f"build{flavor(arch, smp)}.log"
    log.unlink(missing_ok=True)
    print(f"mxh: building MINIX with {cfg.jobs} jobs (log: {log})")
    options = []
    if x11:
        fetch_xsrc(cfg)
        options = ["-x", "-X", str(cfg.xsrc)]
    run_in_container(cfg, ["bash", "releasetools/x86_hdimage.sh", *options], env, log)
    return snapshot(cfg, scratch_img, arch, smp)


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


def usb_files(cfg: Config, arch: str = "i386", smp: bool = False,
              x11: bool = False, sets: str | None = None,
              overlay: Path | None = None) -> tuple[Path, Path]:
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
    """
    obj = obj_dir(cfg, arch, smp)
    usb_dir = obj / "usb"
    env = {"OBJ": str(obj), "JOBS": str(cfg.jobs), "USB_DIR": str(usb_dir),
           "RC": str(cfg.guest_dir / "rc.local"), **tool_env(obj)}
    if arch == "amd64":
        env.update(ARCH="amd64", TOOLCHAIN_TRIPLET="x86_64-elf64-minix-")
    if smp:
        env.update(CONFIG_SMP="yes", CONFIG_MAX_CPUS=str(SMP_MAX_CPUS))
    if x11:
        env["SETS"] = "minix-base minix-comp xbase xcomp xetc xfont xserver"
    if sets:
        env["SETS"] = sets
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


def usb_image(cfg: Config, arch: str = "i386", smp: bool = False,
              x11: bool = False, sets: str | None = None,
              overlay: Path | None = None) -> Path:
    """Make an image for a USB stick from the last build, and return its path.

    grub-mkrescue makes a hybrid image from the files of usb_files(): a
    BIOS boots it from a USB stick (dd) or from a CD.
    """
    pc_dir = grub_pc_dir(cfg)
    usb_dir, log = usb_files(cfg, arch, smp, x11, sets, overlay)
    out_dir = cfg.state / "usb"
    out_dir.mkdir(parents=True, exist_ok=True)
    image = out_dir / f"minix-cs{flavor(arch, smp)}.img"
    with open(log, "a") as f:
        subprocess.run(["grub-mkrescue", "-d", str(pc_dir), "-o", str(image), str(usb_dir)],
                       check=True, stdout=f, stderr=subprocess.STDOUT)
    print(f"mxh: USB image {image} ({image.stat().st_size >> 20} MB)")
    return image


# The GRUB modules of the second stage of the network boot (grub.pxe).
NETBOOT_GRUB_MODULES = ["pxe", "http", "net", "multiboot", "normal", "configfile",
                        "echo", "test"]


def ipxe_image(cfg: Config, url: str) -> Path:
    """Build the iPXE loader that runs the boot script at url, and return it.

    The loader is a USB disk image for a BIOS (ipxe.usb). It gets an
    address with DHCP and runs the boot script. The iPXE source tree is
    in the state directory (ipxe): a clone of the iPXE repository.
    """
    src = cfg.state / "ipxe"
    if not (src / "src" / "Makefile").is_file():
        raise HarnessError(
            f"no iPXE source tree in {src}: clone it first "
            f"(git clone --depth 1 https://github.com/ipxe/ipxe.git {src})")
    work = cfg.state / "netboot-work"
    work.mkdir(parents=True, exist_ok=True)
    out_dir = cfg.state / "netboot"
    out_dir.mkdir(parents=True, exist_ok=True)
    image = out_dir / "ipxe.usb"
    log = cfg.state / "netboot.log"
    log.unlink(missing_ok=True)
    print(f"mxh: building the iPXE loader (log: {log})")
    run_in_container(cfg, ["sh", str(cfg.repo / "harness" / "netboot" / "build-ipxe.sh"),
                           str(src), str(work), url, str(image)],
                     {"JOBS": str(cfg.jobs)}, log)
    return image


def netboot(cfg: Config, url: str, arch: str = "i386", smp: bool = False,
            x11: bool = False, sets: str | None = None,
            overlay: Path | None = None) -> Path:
    """Make the files of the network boot from the last build, and return their directory.

    The boot has two stages. iPXE (ipxe.usb, from a USB device) gets an
    address with DHCP and runs the boot script boot.ipxe. The script starts
    GRUB (grub.pxe), which uses the network of iPXE through PXE. GRUB gets
    grub.cfg, the menu of the USB image, and loads the kernel and the boot
    modules over HTTP.

    iPXE alone cannot load a large RAM disk on some computers: it keeps a
    copy of each file in a heap at the top of the largest memory block
    below 4 GB, and then copies the files to their multiboot addresses in
    the same block. Thus it needs two times the size of the files there.
    GRUB reads each file directly to its address.

    The directory (netboot in the state directory) gets the kernel and the
    boot modules of usb_files(), grub.cfg, grub.pxe, boot.ipxe and
    ipxe.usb. A web server on the host gives the directory at url.
    """
    parts = urllib.parse.urlsplit(url)
    if parts.scheme != "http" or not parts.hostname:
        raise HarnessError(f"the netboot URL must be http://HOST:PORT/, not {url}")
    server = f"{parts.hostname}:{parts.port or 80}"
    base = parts.path.rstrip("/")
    pc_dir = grub_pc_dir(cfg)
    usb_dir, _ = usb_files(cfg, arch, smp, x11, sets, overlay)
    out_dir = cfg.state / "netboot"
    out_dir.mkdir(parents=True, exist_ok=True)
    for old in out_dir.glob("mod*"):
        old.unlink()
    for f in sorted((usb_dir / "boot" / "minix").iterdir()):
        shutil.copy2(f, out_dir / f.name)
    menu = (usb_dir / "boot" / "grub" / "grub.cfg").read_text()
    (out_dir / "grub.cfg").write_text(menu.replace("/boot/minix/", f"{base}/"))
    early = out_dir / "grub-early.cfg"
    early.write_text(f"set root=(http,{server})\nconfigfile {base}/grub.cfg\n")
    subprocess.run(["grub-mkimage", "-d", str(pc_dir), "-O", "i386-pc-pxe",
                    "-o", str(out_dir / "grub.pxe"), "-c", str(early),
                    "-p", f"(http,{server}){base}/", *NETBOOT_GRUB_MODULES], check=True)
    early.unlink()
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
        "chain grub.pxe",
        "goto grub",
        ":shell",
        "echo Type: chain http://HOST:PORT/boot.ipxe",
        "shell",
        "goto grub",
        ""]))
    ipxe_image(cfg, f"http://{server}{base}/boot.ipxe")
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
