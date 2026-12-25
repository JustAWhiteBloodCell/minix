"""Ports: packages that build with meson or autoconf, cross-compiled for MINIX-CS.

Each port is a directory minix/ports/NAME with a file port.toml, an
optional directory patches, and an optional directory files: a tree of
files of MINIX-CS that the port installs below the prefix after the
software of the port (for example a configuration). port.toml gives:

    version = "2.4.134"
    url = "https://example.org/NAME-{version}.tar.xz"
    sha256 = "..."
    build = "meson"            # or "autotools"
    depends = ["other-port"]   # ports to build first
    options = ["-Dfoo=bar"]    # options of meson setup or of configure

The ports use the cross tools and the installed system (destdir) of an amd64
build. The harness copies the destdir to a sysroot (<state>/ports/sysroot)
and installs each port into it, so that a port finds the ports that it
depends on. Each port also goes into its own directory below
<state>/ports/dest; the set of all of them (<state>/ports/stage) goes on
the nodes and into the images.

The ports build in a container of their own (harness/build/ports), because
meson and Mesa need a newer Python than the main build container has.
"""

import hashlib
import shutil
import struct
import subprocess
import tarfile
import tomllib
import urllib.request
from dataclasses import dataclass, field
from pathlib import Path

from . import build
from .config import Config, HarnessError

PREFIX = "/usr/X11R7"
ARCH = "amd64"


@dataclass
class Port:
    name: str
    version: str
    url: str
    sha256: str
    build: str
    depends: list[str] = field(default_factory=list)
    options: list[str] = field(default_factory=list)
    # Meson ports: programs of the port that the build runs on the build
    # host. The build makes them first with a native build of the port
    # (native_options), and puts their directories in PATH.
    native_targets: list[str] = field(default_factory=list)
    native_options: list[str] = field(default_factory=list)
    directory: Path = Path()

    @property
    def archive(self) -> str:
        return self.url.rsplit("/", 1)[-1]

    @property
    def patches(self) -> list[Path]:
        return sorted((self.directory / "patches").glob("*.patch"))

    @property
    def files(self) -> list[Path]:
        """The files of the directory files, which go below PREFIX."""
        return sorted(p for p in (self.directory / "files").rglob("*") if p.is_file())

    def digest(self) -> str:
        """A digest of the recipe, the patches and the files: a change builds
        the port again."""
        h = hashlib.sha256((self.directory / "port.toml").read_bytes())
        for path in self.patches + self.files:
            h.update(str(path.relative_to(self.directory)).encode())
            h.update(path.read_bytes())
        return h.hexdigest()[:16]


def ports_dir(cfg: Config) -> Path:
    return cfg.repo / "minix" / "ports"


def containerfile_dir(cfg: Config) -> Path:
    return cfg.repo / "harness" / "build" / "ports"


def work_dir(cfg: Config) -> Path:
    return cfg.state / "ports"


def load(cfg: Config, name: str) -> Port:
    directory = ports_dir(cfg) / name
    recipe = directory / "port.toml"
    if not recipe.is_file():
        raise HarnessError(f"no port {name} ({recipe} is missing)")
    data = tomllib.loads(recipe.read_text())
    version = data["version"]
    if data.get("build") not in ("meson", "autotools"):
        raise HarnessError(f"{recipe}: build must be meson or autotools")
    return Port(name=name, version=version, url=data["url"].format(version=version),
                sha256=data["sha256"], build=data["build"],
                depends=list(data.get("depends", [])),
                options=[o.format(prefix=PREFIX) for o in data.get("options", [])],
                native_targets=list(data.get("native", {}).get("targets", [])),
                native_options=list(data.get("native", {}).get("options", [])),
                directory=directory)


def all_names(cfg: Config) -> list[str]:
    return sorted(p.name for p in ports_dir(cfg).iterdir() if (p / "port.toml").is_file())


def order(cfg: Config, names: list[str]) -> list[Port]:
    """The ports of names and their dependencies, each after its dependencies."""
    result: list[Port] = []
    done: set[str] = set()
    active: set[str] = set()

    def visit(name: str) -> None:
        if name in done:
            return
        if name in active:
            raise HarnessError(f"the dependencies of port {name} make a loop")
        active.add(name)
        port = load(cfg, name)
        for dep in port.depends:
            visit(dep)
        active.discard(name)
        done.add(name)
        result.append(port)

    for name in names:
        visit(name)
    return result


def fetch(cfg: Config, port: Port) -> Path:
    """Download the source archive of port into the build cache and check it."""
    distfiles = cfg.cache / "distfiles" / "ports"
    distfiles.mkdir(parents=True, exist_ok=True)
    path = distfiles / port.archive
    if not path.is_file():
        print(f"mxh: downloading {port.url}")
        part = path.with_suffix(path.suffix + ".part")
        with urllib.request.urlopen(port.url) as response, open(part, "wb") as out:
            shutil.copyfileobj(response, out)
        part.rename(path)
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    if digest != port.sha256:
        path.unlink()
        raise HarnessError(f"{port.archive}: the SHA-256 sum is {digest}, "
                           f"port.toml gives {port.sha256}")
    return path


def extract(cfg: Config, port: Port, archive: Path) -> Path:
    """Extract the archive into <state>/ports/src and apply the patches."""
    src_root = work_dir(cfg) / "src"
    src_root.mkdir(parents=True, exist_ok=True)
    src = src_root / f"{port.name}-{port.version}"
    stamp = src / ".mxh-port"
    if stamp.is_file() and stamp.read_text() == port.digest():
        return src
    shutil.rmtree(src, ignore_errors=True)
    tmp = src_root / f".{port.name}.tmp"
    shutil.rmtree(tmp, ignore_errors=True)
    tmp.mkdir()
    with tarfile.open(archive) as tar:
        tar.extractall(tmp, filter="tar")
    entries = list(tmp.iterdir())
    top = entries[0] if len(entries) == 1 and entries[0].is_dir() else tmp
    top.rename(src)
    shutil.rmtree(tmp, ignore_errors=True)
    for patch in port.patches:
        result = subprocess.run(["patch", "-p1", "-s", "-d", str(src), "-i", str(patch)])
        if result.returncode != 0:
            raise HarnessError(f"port {port.name}: patch {patch.name} does not apply")
    stamp.write_text(port.digest())
    return src


def sysroot(cfg: Config) -> Path:
    return work_dir(cfg) / "sysroot"


def prepare_sysroot(cfg: Config, obj: Path) -> Path:
    """Copy the destdir of the build to the sysroot of the ports.

    A copy, not hard links: an install of a port can write a file in place.
    rsync copies only the files that changed since the last copy. It
    deletes the other files, also the files of the ports: build_ports()
    copies the ports again, so that no file of an earlier build of a port
    stays.
    """
    dest = obj / f"destdir.{ARCH}"
    if not dest.is_dir():
        raise HarnessError(f"{dest} is missing: run 'mxh build --arch amd64 --smp --x11' first")
    # The ports use libraries of the X tree of the build (for example
    # libX11 and FreeType).
    if not (dest / PREFIX.lstrip("/") / "lib" / "libX11.so").exists():
        raise HarnessError(f"{dest} has no X11: run 'mxh build --arch amd64 --smp --x11' first")
    root = sysroot(cfg)
    root.mkdir(parents=True, exist_ok=True)
    build._check(subprocess.run(["rsync", "-a", "--delete", f"{dest}/", f"{root}/"]))
    return root


def pkg_config_dirs(root: Path) -> list[str]:
    """The pkg-config directories of the sysroot, in the order of the search.

    share/pkgconfig of the prefix comes first: xorgproto installs the
    files of the protocol headers there, and the old X tree of the build
    has older files with the same names in lib/pkgconfig.
    """
    return [f"{root}{PREFIX}/share/pkgconfig", f"{root}{PREFIX}/lib/pkgconfig",
            f"{root}/usr/share/pkgconfig", f"{root}/usr/lib/pkgconfig"]


# The pkg-config variables that give a path on the target, which a port
# compiles into its programs or installs files below: the X server finds the
# DRI drivers of Mesa in dridriverdir of dri.pc, and an input driver
# installs its headers in sdkdir and its module in moduledir of
# xorg-server.pc.
TARGET_VARIABLES = ("dridriverdir", "sdkdir", "moduledir")


def pkg_config_wrapper(cfg: Config) -> Path:
    """Write the pkg-config command of the ports builds.

    PKG_CONFIG_SYSROOT_DIR puts the sysroot before the -I and -L paths of
    --cflags and --libs, and before the paths that --variable gives. A port
    uses most variables in the build, for example xcbincludedir of
    xcb-proto, thus the sysroot is correct for them. The wrapper removes
    the sysroot for the variables of TARGET_VARIABLES.
    """
    path = work_dir(cfg) / "pkg-config"
    names = "|".join(TARGET_VARIABLES)
    path.write_text(f'''#!/bin/sh
for arg; do
	case "$arg" in
	--variable={names.replace("|", "|--variable=")}) unset PKG_CONFIG_SYSROOT_DIR ;;
	esac
done
exec /usr/bin/pkg-config "$@"
''')
    path.chmod(0o755)
    return path


def check_dest(port: Port, dest: Path) -> None:
    """Make sure that port installed its files only below the prefix."""
    prefix = Path(PREFIX).relative_to("/")
    outside = [str(p.relative_to(dest)) for p in dest.rglob("*")
               if p.name != ".mxh-port" and not p.is_dir()
               and not p.relative_to(dest).is_relative_to(prefix)]
    if outside:
        raise HarnessError(f"port {port.name} installed files outside {PREFIX}: "
                           + ", ".join(sorted(outside)[:5]))


def elf_dynamic(path: Path) -> tuple[str | None, list[str]]:
    """The DT_SONAME and the DT_NEEDED names of an ELF64 file, or (None, [])."""
    data = path.read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 2:
        return None, []
    phoff, = struct.unpack_from("<Q", data, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    loads, dynamic = [], None
    for i in range(phnum):
        ptype, _, off, vaddr, _, filesz, _, _ = struct.unpack_from(
            "<IIQQQQQQ", data, phoff + i * phentsize)
        if ptype == 1:
            loads.append((vaddr, off, filesz))
        elif ptype == 2:
            dynamic = (off, filesz)
    if dynamic is None:
        return None, []

    def offset(vaddr: int) -> int:
        for start, off, size in loads:
            if start <= vaddr < start + size:
                return off + vaddr - start
        raise HarnessError(f"{path}: bad address {vaddr:#x} in the dynamic section")

    entries = [struct.unpack_from("<qQ", data, dynamic[0] + i)
               for i in range(0, dynamic[1], 16)]
    strtab = offset(next(v for t, v in entries if t == 5))

    def name(index: int) -> str:
        return data[strtab + index:data.index(b"\0", strtab + index)].decode()

    soname = next((name(v) for t, v in entries if t == 14), None)
    return soname, [name(v) for t, v in entries if t == 1]


def check_needed(port: Port, dest: Path, root: Path) -> None:
    """Make sure that the programs and libraries of port use the libraries of
    the ports, not the libraries of the base system that the ports replace.

    A library of the base system and its port can have different major
    numbers (libxcb.so.2 and libxcb.so.1). If the link of a port finds the
    library of the base system, a process loads both libraries."""
    libdir = root / Path(PREFIX).relative_to("/") / "lib"
    wrong = []
    for path in sorted(dest.rglob("*")):
        if path.is_symlink() or not path.is_file():
            continue
        for needed in elf_dynamic(path)[1]:
            stem = needed.split(".so.")[0] + ".so"
            link = libdir / stem
            if not link.exists() or "/" in stem:
                continue
            current = elf_dynamic(link.resolve())[0]
            if current and current != needed:
                wrong.append(f"{path.relative_to(dest)} needs {needed}, "
                             f"the ports give {current}")
    if wrong:
        raise HarnessError(f"port {port.name} links libraries of the base system: "
                           + "; ".join(wrong[:5]))


def cross_file(cfg: Config, obj: Path, root: Path) -> Path:
    """Write the meson cross file for the tools of obj and the sysroot root."""
    tools = build.tool_dir(obj) / "bin"
    prefix = tools / build.TRIPLETS[ARCH]
    flags = f"'--sysroot={root}'"
    pc_dirs = ", ".join(f"'{d}'" for d in pkg_config_dirs(root))
    text = f"""\
[binaries]
c = ['ccache', '{prefix}clang']
cpp = ['ccache', '{prefix}clang++']
ar = '{prefix}ar'
nm = '{prefix}nm'
strip = '{prefix}strip'
ranlib = '{prefix}ranlib'
objcopy = '{prefix}objcopy'
pkg-config = '{pkg_config_wrapper(cfg)}'

[built-in options]
c_args = [{flags}]
cpp_args = [{flags}]
c_link_args = [{flags}, '-L{root}{PREFIX}/lib', '-Wl,-rpath-link,{root}{PREFIX}/lib', '-Wl,-rpath,{PREFIX}/lib']
cpp_link_args = [{flags}, '-L{root}{PREFIX}/lib', '-Wl,-rpath-link,{root}{PREFIX}/lib', '-Wl,-rpath,{PREFIX}/lib']

[properties]
sys_root = '{root}'
pkg_config_libdir = [{pc_dirs}]

[host_machine]
system = 'minix'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
"""
    path = work_dir(cfg) / f"cross-{ARCH}.ini"
    path.write_text(text)
    return path


def _script(cfg: Config, port: Port, src: Path, out: Path, dest: Path, cross: Path,
            obj: Path, root: Path) -> str:
    """The shell commands that configure, build and install port."""
    jobs = cfg.jobs
    if port.build == "meson":
        options = " ".join(f"'{o}'" for o in port.options)
        native = ""
        if port.native_targets:
            nout = f"{out}-native"
            nopts = " ".join(f"'{o}'" for o in port.native_options)
            targets = " ".join(port.native_targets)
            dirs = ":".join(f"{nout}/{t.rsplit('/', 1)[0]}" for t in port.native_targets)
            native = (f"rm -rf {nout}; "
                      f"meson setup {nout} {src} --buildtype release {nopts}; "
                      f"ninja -C {nout} -j {jobs} {targets}; "
                      f"export PATH={dirs}:$PATH; ")
        return (f"set -e; {native}rm -rf {out}; "
                f"meson setup {out} {src} --cross-file {cross} --prefix {PREFIX} "
                f"--buildtype release -Ddefault_library=shared {options}; "
                f"ninja -C {out} -j {jobs}; "
                f"DESTDIR={dest} meson install -C {out} --no-rebuild --quiet")
    tools = build.tool_dir(obj) / "bin"
    prefix = tools / build.TRIPLETS[ARCH]
    options = " ".join(f"'{o}'" for o in port.options)
    pc = ":".join(pkg_config_dirs(root))
    # autoreconf puts the libtool.m4 of the container, which knows MINIX-CS,
    # in configure. The m4 files of the ports (for example xtrans.m4) are in
    # the sysroot.
    return (f"set -e; rm -rf {out}; mkdir -p {out}; "
            f"export ACLOCAL_PATH={root}{PREFIX}/share/aclocal; "
            f"(cd {src} && autoreconf -fi); cd {out}; "
            f"export PKG_CONFIG_LIBDIR={pc} PKG_CONFIG_SYSROOT_DIR={root} "
            f"PKG_CONFIG={pkg_config_wrapper(cfg)}; "
            f"CC='ccache {prefix}clang --sysroot={root}' "
            f"CXX='ccache {prefix}clang++ --sysroot={root}' "
            f"AR={prefix}ar RANLIB={prefix}ranlib NM={prefix}nm STRIP={prefix}strip "
            # The -L of the sysroot is in LIBS, not in LDFLAGS: libtool puts
            # LDFLAGS before the -L of the build tree, thus a library of
            # the port would link with the old library of the sysroot. The
            # linker searches the -L directories in their order.
            f"LIBS='-L{root}{PREFIX}/lib' "
            f"LDFLAGS='-Wl,-rpath-link,{root}{PREFIX}/lib -Wl,-rpath,{PREFIX}/lib' "
            f"{src}/configure --host=x86_64-elf64-minix --build=x86_64-pc-linux-gnu "
            f"--prefix={PREFIX} --disable-static {options}; "
            f"make -j {jobs}; make install DESTDIR={dest}; "
            # The .la files of libtool hold the paths of the build; the
            # libraries do not need them.
            f"find {dest} -name '*.la' -delete")


def build_ports(cfg: Config, names: list[str], smp: bool = True) -> Path:
    """Build the ports of names and their dependencies. Return the stage directory."""
    obj = build.obj_dir(cfg, ARCH, smp)
    work = work_dir(cfg)
    work.mkdir(parents=True, exist_ok=True)
    root = prepare_sysroot(cfg, obj)
    cross = cross_file(cfg, obj, root)
    stage = work / "stage"
    ccache = cfg.cache / "ccache"
    for port in order(cfg, names or all_names(cfg)):
        src = extract(cfg, port, fetch(cfg, port))
        out = work / "build" / port.name
        dest = work / "dest" / port.name
        stamp = dest / ".mxh-port"
        # A change of the recipe, of the build commands, of the cross file or
        # of the container builds the port again.
        script = _script(cfg, port, src, out, dest, cross, obj, root)
        tag = build.container_tag(cfg, containerfile_dir(cfg))
        commands = script + cross.read_text()
        key = (f"{port.digest()} {port.version} {tag} "
               f"{hashlib.sha256(commands.encode()).hexdigest()[:16]}")
        if stamp.is_file() and stamp.read_text() == key:
            print(f"mxh: port {port.name} {port.version} is up to date")
        else:
            print(f"mxh: building port {port.name} {port.version}")
            old_files = _files(dest)
            shutil.rmtree(dest, ignore_errors=True)
            dest.mkdir(parents=True)
            log = work / "logs" / f"{port.name}.log"
            log.parent.mkdir(exist_ok=True)
            log.write_text("")
            build.run_in_container(
                cfg, ["sh", "-c", script],
                {"CCACHE_DIR": str(ccache), "CCACHE_BASEDIR": str(work)},
                log=log, containerfile_dir=containerfile_dir(cfg))
            check_dest(port, dest)
            install_files(port, dest)
            # The files of the earlier build that are not in the new build
            # also go from the sysroot and the stage.
            for rel in old_files - _files(dest):
                for target in (root, stage):
                    (target / rel).unlink(missing_ok=True)
            stamp.write_text(key)
        # The port goes into the sysroot for the ports that depend on it,
        # and into the stage for the nodes.
        for target in (root, stage):
            target.mkdir(parents=True, exist_ok=True)
            build._check(subprocess.run(["rsync", "-a", "--exclude", ".mxh-port",
                                         f"{dest}/", f"{target}/"]))
        check_needed(port, dest, root)
    return stage


def _files(dest: Path) -> set[Path]:
    """The paths of the files and links in dest, relative to dest."""
    if not dest.is_dir():
        return set()
    return {path.relative_to(dest) for path in dest.rglob("*")
            if (path.is_file() or path.is_symlink()) and path.name != ".mxh-port"}


def install_files(port: Port, dest: Path) -> None:
    """Copy the files of the directory files of port below PREFIX in dest."""
    for path in port.files:
        target = dest / PREFIX.lstrip("/") / path.relative_to(port.directory / "files")
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)
        target.chmod(0o644)


def stage_archive(cfg: Config) -> Path:
    """A tar archive of the stage, for 'mxh push' and the images."""
    stage = work_dir(cfg) / "stage"
    if not stage.is_dir():
        raise HarnessError("no ports are built: run 'mxh build ports' first")
    path = work_dir(cfg) / "ports.tgz"

    def system_owner(info: tarfile.TarInfo) -> tarfile.TarInfo:
        # The files belong to root on MINIX-CS, not to the user of the build.
        info.uid = info.gid = 0
        info.uname, info.gname = "root", "wheel"
        info.mode &= ~0o022
        return info

    with tarfile.open(path, "w:gz", format=tarfile.GNU_FORMAT) as tar:
        for entry in sorted(stage.iterdir()):
            tar.add(entry, arcname=entry.name, filter=system_owner)
    return path
