"""FreeBSD binary compatibility (docs/freebsd-compat.md).

The FreeBSD files that MINIX-CS nodes get in /compat/freebsd come from
base.txz of a FreeBSD release. The harness downloads it once into the build
cache and checks its SHA-256 sum against the value below (from the MANIFEST
of the release). MXH_FREEBSD_MIRROR gives a different server with the same
files, for example the package server of the project.

The test programs of harness/guest/fbsd are FreeBSD programs: the host
compiles them with clang and lld in a container, against the files of
base.txz.
"""

from __future__ import annotations

import hashlib
import os
import subprocess
import tarfile
import urllib.request
from pathlib import Path

from .config import Config, HarnessError

RELEASE = "15.2-RELEASE"
TARGET = "x86_64-unknown-freebsd15.2"
BASE_SHA256 = "832a89c513861f73a8e5c13ef36be481dc06e4d3375c82c306ec76c239437a17"
DEFAULT_MIRROR = "https://download.freebsd.org/releases/amd64"

# The parts of base.txz that the host needs: the files of the run time and
# those for the compiler.
_EXTRACT = ("./bin/", "./lib/", "./libexec/", "./sbin/", "./usr/bin/",
            "./usr/include/", "./usr/lib/", "./usr/libexec/", "./usr/sbin/",
            "./etc/", "./usr/share/locale/C.UTF-8/",
            "./usr/share/locale/en_US.UTF-8/", "./usr/share/keys/pkg/",
            "./usr/share/i18n/")
_SKIP = ("./usr/lib/debug/", "./usr/lib32/")

# The files that a node gets in /compat/freebsd (paths in base.txz, or
# patterns): the dynamic linker, the shared libraries of the base system,
# some programs for the checks and for the scripts of packages. /compat/freebsd is a link to /usr/compat/freebsd,
# because the root file system of a node is small.
RUNTIME = ("libexec/ld-elf.so.1",
           "lib/libc.so.7", "lib/libsys.so.7", "lib/libthr.so.3", "lib/libm.so.5",
           "lib/libgcc_s.so.1", "lib/libedit.so.8", "lib/libtinfow.so.9",
           "lib/libutil.so.10", "lib/libxo.so.0", "lib/libz.so.6",
           "lib/libcxxrt.so.1", "lib/libc++.so.1", "lib/libmd.so.7",
           "bin/sh", "bin/ls", "bin/cat", "bin/echo", "bin/test", "bin/expr",
           "bin/mkdir", "bin/rm", "bin/cp", "bin/mv", "bin/date", "bin/pwd",
           "bin/sleep", "bin/ln", "bin/chmod",
           "lib/libbsdxml.so.4", "lib/libcrypto.so.35",
           "usr/lib/libarchive.so.7", "usr/lib/libbz2.so.4", "usr/lib/liblzma.so.5",
           "usr/lib/libprivatezstd.so.5", "usr/lib/libregex.so.1",
           "usr/bin/bsdtar", "usr/bin/find", "usr/bin/xargs", "usr/bin/sed",
           "usr/bin/sort", "usr/bin/grep", "usr/bin/awk",
           "lib/libcasper.so.1", "lib/libnv.so.1", "lib/libcap_fileargs.so.1",
           "usr/bin/wc", "usr/bin/head", "usr/bin/tail", "usr/bin/cut",
           "usr/bin/tr", "usr/bin/uniq", "usr/bin/diff", "usr/bin/cmp",
           "usr/lib/libdl.so.1", "sbin/ldconfig",
           # All shared libraries of the base system: programs from packages
           # can need any of them (xterm needs libulog.so.0).
           "lib/*.so.*", "usr/lib/*.so.*",
           # The UTF-8 locales: setlocale(3) of a FreeBSD program finds
           # them for LANG=C.UTF-8 or en_US.UTF-8.
           "usr/share/locale/C.UTF-8/LC_CTYPE",
           "usr/share/locale/en_US.UTF-8/LC_COLLATE",
           "usr/share/locale/en_US.UTF-8/LC_CTYPE",
           "usr/share/locale/en_US.UTF-8/LC_MESSAGES",
           "usr/share/locale/en_US.UTF-8/LC_MONETARY",
           "usr/share/locale/en_US.UTF-8/LC_NUMERIC",
           "usr/share/locale/en_US.UTF-8/LC_TIME",
           # The modules and tables of iconv(3).
           "usr/lib/i18n/*", "usr/share/i18n/**/*",
           # The keys of pkg.FreeBSD.org: pkg checks the signature of the
           # catalogue and the packages with them.
           "usr/share/keys/pkg",
           "etc/pkg/FreeBSD.conf",
           # Package scripts run "service ldconfig restart".
           "usr/sbin/service", "bin/kenv", "sbin/sysctl", "usr/bin/basename",
           "usr/bin/env", "usr/bin/id",
           "etc/rc.subr", "etc/defaults/rc.conf", "etc/rc.d/ldconfig",
           # Package scripts add users and groups with pw. The user
           # database of /compat/freebsd starts as a copy of the database
           # of MINIX (install()).
           "usr/sbin/pw", "usr/sbin/pwd_mkdb", "etc/login.conf",
           "etc/login.conf.db",
           # The certificate authorities: pkg and curl check the
           # certificates of HTTPS servers (pkg.FreeBSD.org) with them.
           "etc/ssl/cert.pem", "etc/ssl/certs", "etc/ssl/openssl.cnf",
           # The bootstrap program of pkg: it gets pkg from pkg.FreeBSD.org
           # and checks its signature.
           "usr/sbin/pkg")


def release_dir(cfg: Config) -> Path:
    return cfg.cache / "freebsd" / RELEASE


def base_txz(cfg: Config) -> Path:
    """base.txz of the release, downloaded once and checked."""
    path = release_dir(cfg) / "base.txz"
    if path.exists():
        return path
    path.parent.mkdir(parents=True, exist_ok=True)
    mirror = os.environ.get("MXH_FREEBSD_MIRROR", DEFAULT_MIRROR).rstrip("/")
    url = f"{mirror}/{RELEASE}/base.txz"
    print(f"mxh: downloading {url}")
    tmp = path.with_suffix(".part")
    digest = hashlib.sha256()
    with urllib.request.urlopen(url) as response, open(tmp, "wb") as out:
        while chunk := response.read(1 << 20):
            digest.update(chunk)
            out.write(chunk)
    if digest.hexdigest() != BASE_SHA256:
        tmp.unlink()
        raise HarnessError(f"{url}: wrong SHA-256 sum {digest.hexdigest()}")
    tmp.rename(path)
    return path


def sysroot(cfg: Config) -> Path:
    """The extracted files of base.txz (see _EXTRACT). The stamp file holds
    the list of the extracted parts: a change of _EXTRACT extracts again."""
    root = release_dir(cfg) / "root"
    stamp = release_dir(cfg) / "root.done"
    parts = "\n".join(_EXTRACT) + "\n"
    if stamp.exists() and stamp.read_text() == parts:
        return root
    archive = base_txz(cfg)
    print(f"mxh: extracting {archive} to {root}")
    root.mkdir(parents=True, exist_ok=True)
    subprocess.run(["tar", "-xJf", str(archive), "-C", str(root),
                    *[f"--exclude={x.rstrip('/')}" for x in _SKIP],
                    *[x.rstrip("/") for x in _EXTRACT]], check=True)
    stamp.write_text(parts)
    return root


# The format of the tar file of runtime_tgz(): each file one time.
RUNTIME_FORMAT = "2"


def runtime_tgz(cfg: Config) -> Path:
    """A tar file of the RUNTIME files, to extract in /compat/freebsd. Its
    name changes when RUNTIME or the format of the tar file changes."""
    key = hashlib.sha256("\n".join((RUNTIME_FORMAT, *RUNTIME)).encode()).hexdigest()[:12]
    path = release_dir(cfg) / f"runtime-{key}.tgz"
    if path.exists():
        return path
    root = sysroot(cfg)
    tmp = path.with_suffix(".part")
    # The tar of MINIX does not know the pax headers of the default format.
    names = {str(p.relative_to(root)) for pattern in RUNTIME
             for p in (root.glob(pattern) if "*" in pattern else [root / pattern])}
    # tar.add() adds a directory with all its files: a name below such a
    # directory would be in the tar file two times. An extraction then
    # opens the read-only file of the first copy for writing.
    names = sorted(name for name in names
                   if not any(str(parent) in names for parent in Path(name).parents))
    with tarfile.open(tmp, "w:gz", format=tarfile.USTAR_FORMAT) as tar:
        for name in names:
            tar.add(root / name, arcname=name)
    tmp.rename(path)
    return path


def container(cfg: Config) -> str:
    """The container with clang and lld. Its tag changes when its files change."""
    directory = cfg.repo / "harness" / "freebsd"
    key = hashlib.sha256(b"".join(p.read_bytes() for p in sorted(directory.iterdir())))
    tag = "localhost/mxh-freebsd:" + key.hexdigest()[:12]
    if subprocess.run(["podman", "image", "exists", tag]).returncode != 0:
        print(f"mxh: making the FreeBSD compiler container {tag}")
        subprocess.run(["podman", "build", "-t", tag, str(directory)], check=True)
    return tag


def compile(cfg: Config, sources: list[Path], output: Path, flags: list[str]) -> None:
    """Compile SOURCES into the FreeBSD program OUTPUT."""
    root = sysroot(cfg)
    # A source can be a link to a file of a different directory
    # (harness/guest/fbsd/inotify.c).
    dirs = {root, output.parent.resolve(), *(s.resolve().parent for s in sources)}
    cmd = ["podman", "run", "--rm", "--network=none", "--userns=keep-id",
           "--security-opt", "label=disable"]
    for d in sorted(dirs):
        cmd += ["-v", f"{d}:{d}"]
    cmd += [container(cfg), "clang", f"--target={TARGET}", f"--sysroot={root}",
            "-fuse-ld=lld", "-O1", "-Wall", "-s", "-o", str(output.resolve()),
            *[str(s.resolve()) for s in sources], *flags]
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        raise HarnessError(f"FreeBSD compile of {output.name} failed:\n"
                           f"{result.stdout}{result.stderr}")


def install(cfg: Config, node) -> None:
    """Put the RUNTIME files in /compat/freebsd of NODE, if it does not have
    them. The FreeBSD ldconfig then makes the hints file of ld-elf.so.1, so
    that programs from packages find the libraries in /usr/local/lib.
    /compat/freebsd/etc gets a copy of the users and groups of MINIX (the
    two systems use the same format), so that pw of package scripts adds
    to them and FreeBSD programs know the users of MINIX."""
    tgz = runtime_tgz(cfg)
    digest = hashlib.sha256(tgz.read_bytes()).hexdigest()
    stamp = "/compat/freebsd/.mxh-runtime"
    if node.run(f"cat {stamp}", timeout=60).output.strip() == digest:
        return
    # /home: the root file system of a node is too small for the file, and
    # /usr has no space for both the file and the files in it.
    node.push([tgz], "/home")
    node.run_checked(f"rm -rf /compat/freebsd /usr/compat/freebsd && "
                     f"mkdir -p /compat /usr/compat/freebsd && "
                     f"ln -s /usr/compat/freebsd /compat/freebsd && cd /compat/freebsd && "
                     f"gzip -dc /home/{tgz.name} | tar -xf - && rm /home/{tgz.name} && "
                     f"cp /etc/master.passwd /etc/group etc/ && "
                     f"chmod 600 etc/master.passwd && "
                     f"/compat/freebsd/usr/sbin/pwd_mkdb -p -d "
                     f"/compat/freebsd/etc /compat/freebsd/etc/master.passwd && "
                     f"echo {digest} > {stamp} && "
                     f"/compat/freebsd/sbin/ldconfig -elf /lib /usr/lib /usr/local/lib",
                     timeout=600)
