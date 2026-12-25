"""The packages of the base system, for pkg(8) of FreeBSD.

The build makes sets: a few large archives. This module divides the files of
the sets into packages. distrib/packages/base.rules gives each file its
package. pkg runs in a container of its own (harness/pkg), because the build
host does not have it.

The result is a repository: a directory with the packages and the catalogue.
A package has a digest of its contents (names, modes, owners and data). If the
digest is that of the package in the repository, the package stays as it is,
with its version. Thus a new build replaces only the packages that changed.
"""

import dataclasses
import datetime
import hashlib
import json
import os
import re
import shutil
import subprocess
import tarfile
import tempfile
import urllib.parse
import urllib.request
from pathlib import Path

from . import build, freebsd, ports
from .config import Config, HarnessError

RULES = "distrib/packages/base.rules"
INTERFACE = "distrib/packages/interface"
# The headers that give the format of the messages between the C library and
# the servers.
INTERFACE_HEADERS = [f"minix/include/minix/{name}.h"
                     for name in ("callnr", "com", "ipc", "ipcconst", "vfsif")]
# The kernel provides the interface, and the other packages of the system need
# the same one.
INTERFACE_PROVIDER = "minix-kernel"
INTERFACE_USERS = ("minix-services", "minix-libs", "minix-runtime")
INTERFACE_ANNOTATION = "minix_interface"
# pkg gets the system and its version from the ELF note of the programs. This
# is the name of the same system for packages without programs.
ABI = {"amd64": "MINIX-CS:3:amd64"}
INDEX = "index.json"
# The files of the catalogue that "pkg repo" writes.
CATALOGUE = ("data.pkg", "packagesite.pkg", "meta.conf")
WWW = "https://github.com/JustAWhiteBloodCell/minix"
# A user or the system changes these files: pkg keeps the changes at an
# update, and "pkg check -s" does not examine them. The system writes the logs
# (usr/log).
CONFIG_DIRS = ("etc/", "root/", "usr/etc/", "usr/log/")
# pkg makes these files its own again at each update, also in CONFIG_DIRS.
# pkg keeps a configuration file as text: the databases of pwd_mkdb(8) are
# binary files.
NOT_CONFIG = ("etc/release", "etc/openssl/cert", "etc/pwd.db", "etc/spwd.db")


# --- Rules --------------------------------------------------------------------

@dataclasses.dataclass
class Package:
    name: str
    comment: str
    needs: list[str] = dataclasses.field(default_factory=list)
    # A shell script that pkg runs after it installed the package.
    post_install: str = ""


@dataclasses.dataclass
class Rules:
    packages: dict[str, Package]
    # (pattern, package) in the order of the file. None: no package.
    patterns: list[tuple[re.Pattern, str | None]]

    def package_of(self, path: str) -> str | None:
        """The package of path. None: the file goes in no package."""
        for pattern, name in self.patterns:
            if pattern.fullmatch(path):
                return name
        raise KeyError(path)

    def ignored(self, path: str) -> bool:
        """True if an "ignore" rule matches path. Directories have no rule
        of their own: this is the only rule for them."""
        try:
            return self.package_of(path) is None
        except KeyError:
            return False


def _regex(pattern: str) -> re.Pattern:
    out, depth = "", 0
    for token in re.findall(r"\*\*|.", pattern):
        if token == "**":
            out += ".*"
        elif token == "*":
            out += "[^/]*"
        elif token == "{":
            out, depth = out + "(?:", depth + 1
        elif token == "}" and depth:
            out, depth = out + ")", depth - 1
        elif token == "," and depth:
            out += "|"
        else:
            out += re.escape(token)
    if depth:
        raise HarnessError(f"{RULES}: '{{' without '}}' in {pattern}")
    return re.compile(out)


def parse_rules(text: str) -> Rules:
    """Read the format that the comment at the top of base.rules describes."""
    rules = Rules({}, [])
    name, started = None, False
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        if line.startswith("\t"):
            if not started:
                raise HarnessError(f"{RULES}:{number}: a path before the first package")
            rules.patterns.append((_regex(line.strip()), name))
        elif line == "ignore":
            name, started = None, True
        elif match := re.fullmatch(r"package ([a-z0-9-]+): (.+)", line):
            name, started = match[1], True
            # A package can have more than one place in the order.
            rules.packages.setdefault(name, Package(name, match[2]))
        elif line.startswith("needs ") and name:
            rules.packages[name].needs += line.split()[1:]
        else:
            raise HarnessError(f"{RULES}:{number}: not a rule: {line}")
    for package in rules.packages.values():
        for need in package.needs:
            if need not in rules.packages:
                raise HarnessError(f"{RULES}: {package.name} needs {need}, which is not there")
    return rules


# --- Files --------------------------------------------------------------------

@dataclasses.dataclass
class Entry:
    path: str
    kind: str  # "file", "link" (symbolic) or "dir"
    mode: int
    owner: str
    group: str
    data: str  # the SHA-256 of a file, the target of a link
    size: int = 0


def read_sets(sets: list[Path], stage: Path | None = None, date: int = 0) -> dict[str, Entry]:
    """The files of the sets. With stage, also put the files there, with date
    as their time. The owner and the special mode bits stay only in the
    entries."""
    entries = {}
    for path in sets:
        with tarfile.open(path, "r|gz") as tar:
            for member in tar:
                name = member.name.removeprefix("./").rstrip("/")
                if name in ("", "."):
                    continue
                kind, data = "dir", ""
                target = stage / name if stage else None
                if member.issym():
                    kind, data = "link", member.linkname
                elif member.isfile() or member.islnk():
                    kind = "file"
                elif not member.isdir():
                    raise HarnessError(f"{path.name}: {name} is a special file")
                if target:
                    if not target.resolve().is_relative_to(stage.resolve()) and kind != "link":
                        raise HarnessError(f"{path.name}: {name} goes out of the directory")
                    (target if kind == "dir" else target.parent).mkdir(parents=True, exist_ok=True)
                size = member.size
                if member.islnk():
                    # A hard link: the same contents as an earlier file.
                    first = entries[member.linkname.removeprefix("./")]
                    data, size = first.data, first.size
                    if target:
                        target.unlink(missing_ok=True)
                        target.hardlink_to(stage / first.path)
                elif kind == "file":
                    contents = tar.extractfile(member).read()
                    data = hashlib.sha256(contents).hexdigest()
                    if target:
                        target.unlink(missing_ok=True)
                        target.write_bytes(contents)
                        target.chmod(0o755 if member.mode & 0o111 else 0o644)
                elif kind == "link" and target:
                    target.unlink(missing_ok=True)
                    target.symlink_to(data)
                entries[name] = Entry(name, kind, member.mode & 0o7777, member.uname or "root",
                                      member.gname or "wheel", data, size)
    if stage:
        # pkg writes the times in the packages. The directories come last:
        # a new file changes the time of its directory.
        for name in sorted(entries, reverse=True):
            os.utime(stage / name, (date, date), follow_symlinks=False)
    return entries


def read_tree(root: Path, stage: Path, date: int) -> dict[str, Entry]:
    """The files below root, owned by root, and a copy of them in stage, with
    date as their time. A file of stage with the same path is replaced."""
    entries = {}
    for path in sorted(root.rglob("*")):
        name = path.relative_to(root).as_posix()
        if name.startswith(".mxh-"):
            continue
        target = stage / name
        info = path.lstat()
        mode = info.st_mode & 0o7777
        if path.is_symlink():
            kind, data, size = "link", os.readlink(path), 0
            target.parent.mkdir(parents=True, exist_ok=True)
            target.unlink(missing_ok=True)
            target.symlink_to(data)
        elif path.is_dir():
            # The umask of the host can leave directories writable by the
            # group: pkg and ldconfig refuse such directories.
            kind, data, size, mode = "dir", "", 0, mode & ~0o022
            if target.is_symlink() or target.is_file():
                target.unlink()
            target.mkdir(parents=True, exist_ok=True)
        elif path.is_file():
            kind, size = "file", info.st_size
            data = hashlib.sha256(path.read_bytes()).hexdigest()
            target.parent.mkdir(parents=True, exist_ok=True)
            target.unlink(missing_ok=True)
            shutil.copyfile(path, target)
            target.chmod(0o755 if mode & 0o111 else 0o644)
            mode = 0o755 if mode & 0o111 else 0o644
        else:
            raise HarnessError(f"{path} is a special file")
        entries[name] = Entry(name, kind, mode, "root", "wheel", data, size)
    for name in sorted(entries, reverse=True):
        os.utime(stage / name, (date, date), follow_symlinks=False)
    return entries


def port_comment(port: ports.Port) -> str:
    """The comment of the package of a port: the first sentence of the first
    comment of its port.toml, "# NAME: TEXT", without NAME."""
    lines = []
    for line in (port.directory / "port.toml").read_text().splitlines():
        if not line.startswith("#"):
            break
        lines.append(line.lstrip("#").strip())
    text = " ".join(lines).removeprefix(f"{port.name}:").strip()
    text = re.split(r"[.;] ", text + " ", maxsplit=1)[0].strip().rstrip(".")
    return text[0].upper() + text[1:] if text else port.name


def read_ports(cfg: Config, entries: dict[str, Entry], stage: Path,
               date: int) -> tuple[dict[str, Package], dict[str, list[Entry]], dict[str, str]]:
    """The packages of the ports that 'mxh build ports' built. The files of a
    port replace the files of the sets with the same path in entries and in
    stage. Return the packages, their files and the version of each port. A
    directory that the sets do not have goes in the first port that has it."""
    found, divided, versions = {}, {}, {}
    dest = ports.work_dir(cfg) / "dest"
    for port in ports.order(cfg, ports.all_names(cfg)):
        if not (dest / port.name / ".mxh-port").is_file():
            continue
        files = read_tree(dest / port.name, stage, date)
        own = []
        for name, entry in files.items():
            if entry.kind == "dir":
                if name in entries:
                    continue
            elif entries.get(name, entry).kind == "dir":
                raise HarnessError(f"port {port.name}: {name} is a directory of the system")
            entries[name] = entry
            own.append(entry)
        found[port.name] = Package(port.name, port_comment(port), list(port.depends))
        divided[port.name] = own
        versions[port.name] = port.version
    return found, divided, versions


FREEBSD_RUNTIME = "freebsd-runtime"
FREEBSD_ROOT = "usr/compat/freebsd"
# The directories of /compat/freebsd that FreeBSD pkg writes to. A new file
# goes to /compat/freebsd only if its directory is there.
FREEBSD_DIRS = ("usr/local/bin", "usr/local/sbin", "usr/local/lib", "usr/local/libexec",
                "usr/local/include", "usr/local/etc", "usr/local/share",
                "usr/local/var/db/pkg", "usr/local/var/cache/pkg", "var/db", "var/run",
                "var/tmp", "tmp")
# The configuration of FreeBSD pkg in /compat/freebsd: pkg cannot get the
# ABI from the system, and its database is below /compat/freebsd/usr/local.
FREEBSD_PKG_CONF = """\
ABI = "FreeBSD:15:amd64";
OSVERSION = 1502000;
PKG_DBDIR = "/compat/freebsd/usr/local/var/db/pkg";
PKG_CACHEDIR = "/compat/freebsd/usr/local/var/cache/pkg";
"""
# The kernel modules of FreeBSD do not load on MINIX-CS.
FREEBSD_REPOS = """\
FreeBSD-ports-kmods: { enabled: no }
"""
# The users and groups of MINIX go into /compat/freebsd/etc (the two systems
# use the same format), so that pw of package scripts adds to them, and the
# FreeBSD ldconfig makes the hints file of ld-elf.so.1.
FREEBSD_POST_INSTALL = """\
R=/compat/freebsd
if [ ! -f $R/etc/master.passwd ]; then
	cp /etc/master.passwd /etc/group $R/etc/
	chmod 600 $R/etc/master.passwd
	$R/usr/sbin/pwd_mkdb -p -d $R/etc $R/etc/master.passwd
fi
$R/sbin/ldconfig -elf /lib /usr/lib /usr/local/lib
"""


def read_freebsd(cfg: Config, entries: dict[str, Entry], stage: Path,
                 date: int) -> tuple[Package, list[Entry], str]:
    """The package FREEBSD_RUNTIME: the FreeBSD files of /compat/freebsd
    (freebsd.RUNTIME, not changed), the link /compat/freebsd, and the
    command freebsd-pkg. Return the package, its files and the version of
    FreeBSD."""
    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        root = Path(tmp)
        top = root / FREEBSD_ROOT
        top.mkdir(parents=True)
        with tarfile.open(freebsd.runtime_tgz(cfg)) as tar:
            tar.extractall(top, filter="tar")
        for d in FREEBSD_DIRS:
            (top / d).mkdir(parents=True, exist_ok=True)
        (top / "usr/local/etc/pkg.conf").write_text(FREEBSD_PKG_CONF)
        (top / "usr/local/etc/pkg/repos").mkdir(parents=True)
        (top / "usr/local/etc/pkg/repos/FreeBSD.conf").write_text(FREEBSD_REPOS)
        (root / "compat").mkdir()
        (root / "compat" / "freebsd").symlink_to(f"/{FREEBSD_ROOT}")
        (root / "usr" / "sbin").mkdir()
        command = root / "usr" / "sbin" / "freebsd-pkg"
        shutil.copyfile(cfg.repo / "distrib" / "packages" / "freebsd-pkg.sh", command)
        command.chmod(0o755)
        files = read_tree(root, stage, date)
    own = []
    for name, entry in files.items():
        if name in entries:
            if entry.kind != "dir" or entries[name].kind != "dir":
                raise HarnessError(f"{FREEBSD_RUNTIME}: the system has {name}")
            continue
        entries[name] = entry
        own.append(entry)
    package = Package(FREEBSD_RUNTIME, f"The FreeBSD {freebsd.RELEASE} run time for "
                      "FreeBSD programs and packages in /compat/freebsd",
                      post_install=FREEBSD_POST_INSTALL)
    return package, own, freebsd.RELEASE.split("-")[0]


def divide(rules: Rules, entries: dict[str, Entry]) -> dict[str, list[Entry]]:
    """The files of each package. An error if a file has no package."""
    result, missing = {}, []
    for path in sorted(entries):
        if entries[path].kind == "dir":
            continue
        try:
            name = rules.package_of(path)
        except KeyError:
            missing.append(path)
            continue
        if name:
            result.setdefault(name, []).append(entries[path])
    if missing:
        raise HarnessError(f"{len(missing)} files have no package. Add them to {RULES}:\n  "
                           + "\n  ".join(missing[:20]))
    # The directories go to the package of most of the system. pkg makes the
    # directories of the other packages when it needs them.
    result.setdefault("minix-runtime", []).extend(
        entries[path] for path in sorted(entries)
        if entries[path].kind == "dir" and not rules.ignored(path))
    return result


def digest(package: Package, entries: list[Entry], caps: dict) -> str:
    """A hash of all that a user gets from the package."""
    fields = dataclasses.asdict(package)
    if not fields["post_install"]:
        del fields["post_install"]
    data = [fields,
            [(*dataclasses.astuple(e), is_config(e)) for e in entries]]
    if caps:
        data.append(caps)
    return hashlib.sha256(json.dumps(data).encode()).hexdigest()


# --- The repository -----------------------------------------------------------

def is_config(entry: Entry) -> bool:
    return (entry.kind == "file" and entry.path.startswith(CONFIG_DIRS)
            and not entry.path.startswith(NOT_CONFIG))


def code_digest(texts: list[str]) -> str:
    """The SHA-256 of C texts without comments and spaces."""
    text = re.sub(r"/\*.*?\*/|//[^\n]*", " ", "".join(texts), flags=re.S)
    return hashlib.sha256(" ".join(text.split()).encode()).hexdigest()


def headers_digest(cfg: Config) -> str:
    """The digest of INTERFACE_HEADERS."""
    return code_digest([(cfg.repo / name).read_text() for name in INTERFACE_HEADERS])


def read_interface(cfg: Config) -> tuple[int, str]:
    """The number and the digest in INTERFACE."""
    values = dict(line.split(None, 1) for line in (cfg.repo / INTERFACE).read_text().splitlines()
                  if line.strip() and not line.startswith("#"))
    return int(values["number"]), values["digest"].strip()


def set_interface(cfg: Config, change: str) -> int:
    """Write the digest of the headers to INTERFACE. change: "new" gives a new
    number, "same" keeps it. Return the number."""
    number, _ = read_interface(cfg)
    number += change == "new"
    path = cfg.repo / INTERFACE
    lines = [line for line in path.read_text().splitlines()
             if line.startswith("#") or not line.strip()]
    path.write_text("\n".join(lines + [f"number {number}",
                                        f"digest {headers_digest(cfg)}"]) + "\n")
    print(f"mxh: interface {number} in {INTERFACE}: commit it with the headers")
    return number


def interface(cfg: Config) -> int:
    """The interface number. Stop if the headers changed and INTERFACE did not."""
    number, recorded = read_interface(cfg)
    if recorded != headers_digest(cfg):
        raise HarnessError(
            f"the message headers changed ({', '.join(INTERFACE_HEADERS)}), but not "
            f"{INTERFACE}. If the format of a message changed, run 'mxh build packages "
            f"--interface new'. If only new messages were added, run 'mxh build packages "
            f"--interface same'.")
    return number


def capabilities(name: str, number: int) -> dict:
    """The provides, requires and annotations of the manifest of the package
    name. "pkg rquery" cannot show provides: minix-update reads the
    annotation INTERFACE_ANNOTATION."""
    note = {"annotations": {INTERFACE_ANNOTATION: str(number)}}
    if name == INTERFACE_PROVIDER:
        return {"provides": [f"minix-interface-{number}"], **note}
    if name in INTERFACE_USERS:
        return {"requires": [f"minix-interface-{number}"], **note}
    return {}


def manifest(package: Package, entries: list[Entry], version: str, abi: str, commit: str,
             content: str, versions: dict[str, str], caps: dict,
             categories: dict[str, str] | None = None) -> dict:
    """The manifest of a package, for 'pkg create -M'. The origin of the
    package and of its dependencies is CATEGORY/NAME: base (the base
    system, the default in categories), ports or compat."""
    categories = categories or {}
    category = categories.get(package.name, "base")
    caps = dict(caps)
    notes = caps.pop("annotations", {})
    scripts = {"post-install": package.post_install} if package.post_install else {}
    return {**caps, **({"scripts": scripts} if scripts else {}),
        "name": package.name, "version": version, "origin": f"{category}/{package.name}",
        "comment": package.comment, "desc": package.comment + ".",
        "maintainer": "minix-cs", "www": WWW, "prefix": "/", "abi": abi,
        "categories": [category],
        "annotations": {"commit": commit, "digest": content, **notes},
        "deps": {need: {"origin": f"{categories.get(need, 'base')}/{need}",
                        "version": versions[need]}
                 for need in package.needs},
        "config": [f"/{e.path}" for e in entries if is_config(e)],
    }


def plist(entries: list[Entry]) -> str:
    """The list of the files of a package, with owners and modes."""
    lines = []
    for e in entries:
        keyword = "@dir" if e.kind == "dir" else "@"
        lines.append(f"{keyword}({e.owner},{e.group},{e.mode:o},) /{e.path}")
    return "\n".join(lines) + "\n"


def container(cfg: Config) -> str:
    """The container with pkg. Its tag changes when its files change."""
    directory = cfg.containerfile_dir.parent / "pkg"
    key = hashlib.sha256(b"".join(p.read_bytes() for p in sorted(directory.iterdir())))
    tag = "localhost/mxh-pkg:" + key.hexdigest()[:12]
    if subprocess.run(["podman", "image", "exists", tag]).returncode != 0:
        print(f"mxh: making the pkg container {tag}")
        subprocess.run(["podman", "build", "-t", tag, str(directory)], check=True)
    return tag


def run_pkg(cfg: Config, script: str, mounts: list[Path], abi: str, root: bool = False) -> str:
    """Run a shell script with pkg in its container, without a network, and
    return its output. root: as the root of the container."""
    cmd = ["podman", "run", "--rm", "--network=none", "--security-opt", "label=disable",
           "-e", f"ABI={abi}", *([] if root else ["--userns=keep-id"])]
    for path in mounts:
        cmd += ["-v", f"{path}:{path}"]
    result = subprocess.run([*cmd, container(cfg), "sh", "-ec", script],
                            capture_output=True, text=True)
    if result.returncode != 0:
        raise HarnessError(f"pkg failed:\n{result.stdout}{result.stderr}")
    return result.stdout


def sets_dir(cfg: Config, arch: str, smp: bool) -> Path:
    return build.obj_dir(cfg, arch, smp) / "releasedir" / arch / "binary" / "sets"


def repository(cfg: Config, arch: str, smp: bool) -> Path:
    return cfg.state / "packages" / f"minix{build.flavor(arch, smp)}"


def last_build(cfg: Config, arch: str, smp: bool) -> tuple[dict, list[Path]]:
    """The record of the last build, and its sets."""
    if arch not in ABI:
        raise HarnessError(f"no packages for {arch}")
    obj = build.obj_dir(cfg, arch, smp)
    try:
        record = json.loads((obj / build.RECORD).read_text())
    except FileNotFoundError:
        raise HarnessError(f"no complete build in {obj}: run 'mxh build' first") from None
    return record, sorted(sets_dir(cfg, arch, smp).glob("*.tgz"))


def make(cfg: Config, arch: str, smp: bool = False, repo: Path | None = None,
         renew: bool = False, number: int | None = None, with_ports: bool = False,
         with_freebsd: bool = False) -> Path:
    """Make the packages of the last build, and the catalogue, in the
    repository of the build or in repo. With with_ports, also make a package
    of each port that 'mxh build ports' built (read_ports). With
    with_freebsd, also make the package FREEBSD_RUNTIME (read_freebsd). The
    tests of updates use the other arguments: renew gives all packages a new
    version, and number is the interface number in place of that of
    INTERFACE."""
    record, sets = last_build(cfg, arch, smp)
    obj = build.obj_dir(cfg, arch, smp)
    rules = parse_rules((cfg.repo / RULES).read_text())
    repo = repo or repository(cfg, arch, smp)
    repo.mkdir(parents=True, exist_ok=True)
    work = obj / "packages"
    shutil.rmtree(work, ignore_errors=True)
    stage = work / "stage"
    stage.mkdir(parents=True)
    print(f"mxh: packages of {record['revision'][:12]} from {len(sets)} sets")
    # The date of the commit: a later commit gives a higher version.
    date = int(build.git(cfg, "log", "-1", "--format=%ct", record["revision"]))
    entries = read_sets(sets, stage, date)
    port_packages, port_files, port_versions = {}, {}, {}
    if with_ports:
        port_packages, port_files, port_versions = read_ports(cfg, entries, stage, date)
        if not port_packages:
            raise HarnessError("no ports: run 'mxh build ports' first")
    categories = dict.fromkeys(port_packages, "ports")
    if with_freebsd:
        package, files, port_versions[package.name] = read_freebsd(cfg, entries, stage, date)
        port_packages[package.name], port_files[package.name] = package, files
        categories[package.name] = "compat"
    # The files of these packages are not in the packages of the sets.
    replaced = {e.path for files in port_files.values() for e in files}
    entries = {name: e for name, e in entries.items() if name not in replaced}
    divided = {**divide(rules, entries), **port_files}
    packages = {**rules.packages, **port_packages}
    number = number or interface(cfg)
    caps = {name: capabilities(name, number) for name in divided}

    index_file = repo / INDEX
    index = json.loads(index_file.read_text()) if index_file.is_file() else {}
    version = datetime.datetime.fromtimestamp(date, datetime.timezone.utc).strftime(
        "%Y%m%d.%H%M%S")
    new_index, changed = {}, []
    for name, files in divided.items():
        content = digest(packages[name], files, caps[name])
        old = index.get(name)
        if not renew and old and old["digest"] == content and (repo / old["file"]).is_file():
            new_index[name] = old
            continue
        # A port has the version of its software first.
        base = f"{port_versions[name]}.{version}" if name in port_versions else version
        this = base
        if old and old["version"].startswith(base):
            # A build with changes that are not committed, or new rules.
            this = f"{base}.{int((old['version'][len(base) + 1:] or '0')) + 1}"
        changed.append(name)
        new_index[name] = {"version": this, "digest": content, "file": f"{name}-{this}.pkg",
                           "files": sum(e.kind != "dir" for e in files),
                           "size": sum(e.size for e in files), "commit": record["revision"]}
    versions = {name: item["version"] for name, item in new_index.items()}
    new = work / "new"
    new.mkdir()
    commands = []
    for name in changed:
        item, files = new_index[name], divided[name]
        (work / f"{name}.json").write_text(json.dumps(manifest(
            packages[name], files, item["version"], ABI[arch], record["revision"],
            item["digest"], versions, caps[name], categories)))
        (work / f"{name}.plist").write_text(plist(files))
        commands.append(f"pkg create -q -r {stage} -M {work}/{name}.json "
                        f"-p {work}/{name}.plist -T 0 -o {new}")
    if commands:
        (work / "commands").write_text("\n".join(commands) + "\n")
        run_pkg(cfg, f"export SOURCE_DATE_EPOCH={date}\n"
                f"xargs -P {cfg.jobs} -I CMD sh -c CMD < {work}/commands", [work], ABI[arch])
    for name in changed:
        shutil.move(new / new_index[name]["file"], repo / new_index[name]["file"])
    keep = {item["file"] for item in new_index.values()}
    for old_file in repo.glob("*.pkg"):
        if old_file.name not in keep and old_file.name not in CATALOGUE:
            old_file.unlink()
    if commands or keep != {item["file"] for item in index.values()}:
        run_pkg(cfg, f"pkg repo -q {repo}", [repo], ABI[arch])
    index_file.write_text(json.dumps(new_index, indent=1) + "\n")
    # The build of the packages: 'mxh build --prebuilt' compares its commit
    # and options with the checkout.
    (repo / build.RECORD).write_text(json.dumps(record) + "\n")
    shutil.rmtree(work)
    for name in changed:
        item = new_index[name]
        size = (repo / item["file"]).stat().st_size
        print(f"  {name:24} {item['version']:18} {item['files']:6} files {size / 1e6:8.1f} MB")
    print(f"mxh: {len(changed)} of {len(new_index)} packages are new: {repo}")
    return repo


# --- Releases -------------------------------------------------------------------

KEEP_RELEASES = 14
LATEST = "latest"
# pkg repo does not read a directory whose name starts with '.'.
PART = ".part"


# The signing command of 'pkg repo' (pkg-repo(8)). pkg gives it the checksum
# of the catalogue. It signs the checksum, and gives the public key with the
# signature: the systems trust the fingerprint of that key ("fingerprints").
# "pkg key --sign" writes one byte (0) after the signature: head removes it.
SIGN = """read -r sum
echo SIGNATURE
printf %s "$sum" | pkg key --sign -t rsa "$1" | head -c -1
echo
echo CERT
pkg key --public -t rsa "$1"
echo END
"""


def releases(directory: Path) -> list[Path]:
    """The releases in directory, the oldest first. The names of releases sort
    by time. A release that is not complete has the suffix PART."""
    return sorted(p for p in directory.iterdir()
                  if p.is_dir() and not p.is_symlink() and not p.name.endswith(PART))


def same_file(a: Path, b: Path) -> bool:
    if a.stat().st_size != b.stat().st_size:
        return False
    with open(a, "rb") as fa, open(b, "rb") as fb:
        while True:
            block = fa.read(1 << 20)
            if block != fb.read(1 << 20):
                return False
            if not block:
                return True


def publish(cfg: Config, source: Path, root: Path, arch: str, key: Path,
            release: str | None = None, keep: int = KEEP_RELEASES,
            notes: dict[str, str] | None = None) -> Path:
    """Publish the packages of the repository source as a new release in
    root/arch (docs/packaging.md, "Hosting"). Return the release directory.

    The release gets all packages. A package that is equal to the one in the
    release that 'latest' points to is a hard link to that file. The RSA key
    'key' signs the catalogue (SIGN); the key goes only into the container of
    pkg, which has no network. Then 'latest' points to the new release, in
    one step, and only the newest 'keep' releases stay. 'notes' are more
    files of the release: names and texts.
    """
    if arch not in ABI:
        raise HarnessError(f"no packages for {arch}")
    if keep < 1:
        raise HarnessError("at least one release must stay")
    files = sorted(source.glob("minix-*.pkg"))
    if not files:
        raise HarnessError(f"no packages in {source}")
    if not key.is_file():
        raise HarnessError(f"no signing key {key}")
    release = release or datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%d-%H%M%S")
    if release.startswith(".") or release.endswith(PART) or "/" in release or \
            release == LATEST:
        raise HarnessError(f"not a name for a release: {release}")
    directory = root / arch
    directory.mkdir(parents=True, exist_ok=True)
    final = directory / release
    if final.exists():
        raise HarnessError(f"the release {final} exists")
    latest = directory / LATEST
    previous = latest.resolve() if latest.is_symlink() else None

    work = directory / f"{release}{PART}"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir()
    linked = 0
    for path in files:
        old = previous / path.name if previous is not None else None
        if old is not None and old.is_file() and same_file(path, old):
            os.link(old, work / path.name)
            linked += 1
        else:
            shutil.copy2(path, work / path.name)
    if (source / build.RECORD).is_file():
        shutil.copy2(source / build.RECORD, work / build.RECORD)
    # Only the container of pkg, which has no network, reads the key. The
    # state directory is not there in a new checkout.
    keys = Path(cfg.state) / f".publish-key-{os.getpid()}"
    keys.parent.mkdir(parents=True, exist_ok=True)
    keys.mkdir(mode=0o700)
    try:
        shutil.copy2(key, keys / "repo.key")
        (keys / "sign.sh").write_text(SIGN)
        run_pkg(cfg, f"pkg repo -q {work} signing_command: sh {keys}/sign.sh {keys}/repo.key",
                [work, keys], ABI[arch])
    finally:
        shutil.rmtree(keys)
    for name, text in (notes or {}).items():
        (work / name).write_text(text)
    for path in work.iterdir():
        path.chmod(0o644)
    work.chmod(0o755)
    work.rename(final)

    pointer = directory / f".{LATEST}-{release}"
    pointer.unlink(missing_ok=True)
    pointer.symlink_to(release)
    pointer.replace(latest)

    for old_release in releases(directory)[:-keep]:
        if old_release != final:
            shutil.rmtree(old_release)
    print(f"mxh: release {release} with {len(files)} packages ({len(files) - linked} new): "
          f"{final}")
    return final


# The file in a release with the number of the Jenkins build of its packages.
BUILD_FILE = "BUILD"
# The artifacts of the Jenkins job (harness/ci/Jenkinsfile, stage "Packages").
ARTIFACT_DIR = "packages/minix-amd64-smp/"


def _get(url: str) -> bytes:
    with urllib.request.urlopen(url, timeout=300) as response:
        return response.read()


def publish_from_jenkins(cfg: Config, url: str, job: str, root: Path, arch: str, key: Path,
                         keep: int = KEEP_RELEASES) -> Path | None:
    """Publish the packages of the last stable build of 'job' on the Jenkins
    server url, if 'latest' does not have them. A stable build passed all
    stages and tests. Only a build of master has packages. Return the new
    release, or None if there is nothing new.
    """
    base = f"{url.rstrip('/')}/job/{urllib.parse.quote(job)}/lastStableBuild"
    info = json.loads(_get(f"{base}/api/json?tree=number,timestamp,result,"
                           "actions[parameters[name,value]],artifacts[relativePath]"))
    number = info["number"]
    params = {p["name"]: p.get("value") for action in info.get("actions") or []
              if action and "parameters" in action for p in action["parameters"]}
    if (params.get("REF") or "master") != "master":
        raise HarnessError(f"build {number} of {job} is not of master")
    files = [a["relativePath"] for a in info.get("artifacts") or []
             if a["relativePath"].startswith(ARTIFACT_DIR)]
    if not any(f.endswith(".pkg") for f in files):
        raise HarnessError(f"build {number} of {job} has no packages")
    latest = root / arch / LATEST
    if latest.is_symlink() and (latest / BUILD_FILE).is_file() and \
            (latest / BUILD_FILE).read_text().strip() == str(number):
        print(f"mxh: the release {latest.resolve().name} has the packages of build {number}")
        return None
    cfg.state.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=cfg.state) as tmp:
        source = Path(tmp)
        for name in files:
            target = source / name[len(ARTIFACT_DIR):]
            if "/" in target.relative_to(source).as_posix():
                continue
            target.write_bytes(_get(f"{base.rsplit('/', 1)[0]}/{number}/artifact/"
                                    f"{urllib.parse.quote(name)}"))
        stamp = datetime.datetime.fromtimestamp(info["timestamp"] / 1000,
                                                datetime.timezone.utc)
        return publish(cfg, source, root, arch, key, f"{stamp:%Y%m%d-%H%M%S}-b{number}",
                       keep, {BUILD_FILE: f"{number}\n"})


def make_key(cfg: Config, key: Path) -> Path:
    """Make an RSA signing key 'key' (mode 0600) and its public key key.pub.
    Return the public key."""
    if key.exists():
        raise HarnessError(f"{key} exists")
    key = key.resolve()
    key.parent.mkdir(parents=True, exist_ok=True)
    public = run_pkg(cfg, f"umask 077; pkg key --create -t rsa {key} 2>/dev/null",
                     [key.parent], ABI["amd64"])
    key.chmod(0o600)
    pub = key.with_name(key.name + ".pub")
    pub.write_text(public)
    return pub


def fingerprint(public_key: Path) -> str:
    """The file that makes pkg trust a key (in /usr/share/keys/pkg/trusted)."""
    digest = hashlib.sha256(public_key.read_bytes()).hexdigest()
    return f'function: "sha256"\nfingerprint: "{digest}"\n'


# --- The check of the repository ----------------------------------------------

# Install packages in an empty root, as an installer does.
INSTALL = """
mkdir -p /tmp/conf
echo 'minix: {{ url: "file://{repo}", enabled: yes, signature_type: none }}' >/tmp/conf/minix.conf
export ASSUME_ALWAYS_YES=yes
P="pkg -r /tmp/root -o REPOS_DIR=/tmp/conf -o RUN_SCRIPTS=no"
mkdir /tmp/root
$P update -q
"""


def packages_of_sets(cfg: Config, arch: str, smp: bool, names: list[str]) -> list[str]:
    """The packages that have the files of the sets names of the last build."""
    rules = parse_rules((cfg.repo / RULES).read_text())
    entries = read_sets([sets_dir(cfg, arch, smp) / f"{name}.tgz" for name in names])
    return sorted(name for name, items in divide(rules, entries).items() if items)


# The sets of the X Window System. A system with them gets the X server, Mesa
# and the other ports of 'mxh build ports' (minix/ports).
X_SETS = {"xbase", "xcomp", "xetc", "xfont", "xserver"}


def image_packages(cfg: Config, arch: str, smp: bool, names: list[str],
                   repo: Path | None = None) -> list[str]:
    """The packages of the repository of the build, or of repo, that a
    system with the sets names gets: the packages that have the files of the
    sets, and with an X set all packages of the ports. The packages of the
    ports replace the files of the sets with the same paths, thus a package
    of the sets that has only such files is not in the repository."""
    repo = repo or repository(cfg, arch, smp)
    present = set(all_packages(repo))
    result = [name for name in packages_of_sets(cfg, arch, smp, names) if name in present]
    if X_SETS & set(names):
        port_names = [name for name in ports.all_names(cfg) if name in present]
        if not port_names:
            raise HarnessError(f"no packages of the ports in {repo}: run "
                               "'mxh build packages --with-ports' first")
        result += port_names
    return sorted(set(result))


def mtree_name(path: str) -> str:
    """A path as mtree(8) writes it: other characters as octal escapes."""
    return "".join(c if c.isascii() and (c.isalnum() or c in "/._-+,:@=~%^") else
                   "".join(f"\\{b:03o}" for b in c.encode()) for c in path)


# The directories of the base system, with their owners and modes.
SYSTEM_DIRS = "etc/mtree/NetBSD.dist.base"


def system_dirs(cfg: Config) -> dict[str, tuple[int, int, int]]:
    """The directories of SYSTEM_DIRS: path, user ID, group ID and mode. The
    file is an mtree(8) specification with "/set" lines and only the uid, gid
    and mode keywords."""
    defaults = {"uid": "0", "gid": "0", "mode": "755"}
    result = {}
    for line in (cfg.repo / SYSTEM_DIRS).read_text().splitlines():
        words = line.split()
        if not words or words[0].startswith("#"):
            continue
        keywords = dict(w.split("=", 1) for w in words[1:] if "=" in w)
        if words[0] == "/set":
            defaults.update(keywords)
        elif words[0].startswith("./"):
            values = {**defaults, **keywords}
            result[words[0][2:]] = (int(values["uid"]), int(values["gid"]),
                                    int(values["mode"], 8))
    return result


def all_packages(repo: Path) -> list[str]:
    """The names of the packages of the repository repo."""
    return sorted(json.loads((repo / INDEX).read_text()))


def install_root(cfg: Config, arch: str, smp: bool, dest: Path,
                 names: list[str] | None = None, repo: Path | None = None) -> Path:
    """Install packages of the repository of the last build into the empty
    directory dest/system, as an installer does: all packages, or only names
    and the packages that they need. The system has the database of pkg.
    Write dest/spec, an mtree(8) specification of all files with the owners
    and the modes that pkg gave them: the image uses it in place of the
    specifications of the sets, with the directories of the system that no
    package has. With repo, the packages come from that repository. Return
    dest.
    """
    repo = repo or repository(cfg, arch, smp)
    if not (repo / "packagesite.pkg").is_file():
        raise HarnessError(f"no repository in {repo}: run 'mxh build packages' first")
    shutil.rmtree(dest, ignore_errors=True)
    dest.mkdir(parents=True)
    wanted = " ".join(names or all_packages(repo))
    # The copy gets the owner of the host user (--no-same-owner), thus the
    # host can remove it. The list keeps the owners that pkg gave the files.
    listing = run_pkg(cfg, INSTALL.format(repo=repo) + f"""
$P install -q {wanted}
$P check -q -s -a
cd /tmp/root
find . -mindepth 1 -printf '%y %U %G %m %P\\0%l\\0'
mkdir {dest}/system
tar -cf - . | tar -xf - --no-same-owner -C {dest}/system
""", [repo, dest], ABI[arch], root=True)
    types = {"f": "file", "d": "dir", "l": "link"}
    fields = listing.split("\0")
    lines = [". type=dir uid=0 gid=0 mode=0755\n"]
    for head, link in zip(fields[0::2], fields[1::2]):
        kind, uid, gid, mode, path = head.lstrip("\n").split(" ", 4)
        if kind not in types:
            raise HarnessError(f"pkg installed a file of type {kind}: {path}")
        line = f"./{mtree_name(path)} type={types[kind]} uid={uid} gid={gid} mode={int(mode, 8):04o}"
        if kind == "l":
            line += f" link={mtree_name(link)}"
        lines.append(line + "\n")
    # The directories that no package has (/dev) come from the list of the
    # directories of the system.
    rules = parse_rules((cfg.repo / RULES).read_text())
    for path, (uid, gid, mode) in system_dirs(cfg).items():
        if rules.ignored(path):
            (dest / "system" / path).mkdir(parents=True, exist_ok=True)
            lines.append(f"./{mtree_name(path)} type=dir uid={uid} gid={gid} mode={mode:04o}\n")
    (dest / "spec").write_text("".join(lines))
    return dest


def missing_libraries(cfg: Config, arch: str, smp: bool, name: str) -> list[str]:
    """Install only the package name. The result is the shared libraries that
    pkg did not install with it."""
    repo = repository(cfg, arch, smp)
    out = run_pkg(cfg, INSTALL.format(repo=repo) + f"$P install -q {name}\n"
                  "$P check -d -a -n 2>&1 || true", [repo], ABI[arch], root=True)
    return [line for line in out.splitlines() if "missing" in line]


def interface_mix(cfg: Config, arch: str, smp: bool) -> dict[str, bool]:
    """Check that pkg does not install a mix of interfaces. A test package
    needs the interface of the kernel. A second repository has its next
    version, which needs the next interface, and a kernel that provides it.
    An upgrade of the test package must also upgrade the kernel, and pkg must
    refuse it if the kernel is locked. Return the results: title, True if it
    passed.

    pkg ignores a requirement that no package provides: thus each release must
    have all packages of the system (publish() does that)."""
    repo = repository(cfg, arch, smp)
    number = read_interface(cfg)[0]

    def package(name: str, version: str, out: str, **caps) -> str:
        text = json.dumps({
            "name": name, "version": version, "origin": f"test/{name}", "comment": "Test",
            "desc": "Test.", "maintainer": "minix-cs", "www": WWW, "prefix": "/",
            "abi": ABI[arch], **caps})
        return (f"echo '{text}' >/tmp/test/m.json && "
                f"pkg create -q -M /tmp/test/m.json -o {out}")

    version = "$($P query %v minix-kernel)"
    out = run_pkg(cfg, INSTALL.format(repo=repo) + "\n".join([
        "mkdir -p /tmp/test/old /tmp/test/repo",
        package("test-interface", "1", "/tmp/test/old",
                requires=[f"minix-interface-{number}"]),
        package("test-interface", "2", "/tmp/test/repo",
                requires=[f"minix-interface-{number + 1}"]),
        package("minix-kernel", "99999999", "/tmp/test/repo",
                provides=[f"minix-interface-{number + 1}"]),
        "pkg repo -q /tmp/test/repo",
        "$P install -q minix-kernel",
        "$P add -q /tmp/test/old/test-interface-1.pkg && echo same-ok",
        "echo 'test: { url: \"file:///tmp/test/repo\", enabled: yes, "
        "signature_type: none }' >/tmp/conf/test.conf",
        "$P update -q",
        "$P lock -q minix-kernel",
        "$P upgrade -q test-interface >/dev/null 2>&1 || true",
        "echo locked: $($P query %v test-interface) " + version,
        "$P unlock -q minix-kernel",
        "$P upgrade -q test-interface",
        "echo free: $($P query %v test-interface) " + version, ""]),
        [repo], ABI[arch], root=True)
    lines = dict(line.split(":", 1) for line in out.splitlines() if ":" in line)
    locked = lines.get("locked", "").split()
    free = lines.get("free", "").split()
    texts = [(cfg.repo / name).read_text() for name in INTERFACE_HEADERS]
    comment = [texts[0] + "/* A comment. */\n", *texts[1:]]
    change = [texts[0] + "#define TEST_CALL 1\n", *texts[1:]]
    try:
        interface(cfg)
        recorded = True
    except HarnessError:
        recorded = False
    return {
        f"{INTERFACE} has the digest of the message headers": recorded,
        "a new comment does not change the digest of the headers":
            code_digest(comment) == code_digest(texts),
        "a new definition changes the digest of the headers":
            code_digest(change) != code_digest(texts),
        f"pkg installs a package that needs interface {number} with the kernel":
            "same-ok" in out,
        f"pkg refuses a package that needs interface {number + 1} if the kernel "
        f"cannot change": len(locked) == 2 and locked[0] == "1" and locked[1] != "99999999",
        f"a package that needs interface {number + 1} brings the kernel that provides it":
            free == ["2", "99999999"],
    }


def files_with_path(sets: list[Path], path: Path) -> list[str]:
    """The files of the sets that contain path. Such a file is different in
    each checkout, and its package is then always new."""
    found = []
    for name in sets:
        with tarfile.open(name, "r|gz") as tar:
            for member in tar:
                if member.isfile() and str(path).encode() in tar.extractfile(member).read():
                    found.append(member.name.removeprefix("./"))
    return found


def compare_with_sets(cfg: Config, arch: str, smp: bool, with_ports: bool = False,
                      repo: Path | None = None) -> list[str]:
    """Install all packages of the repository of the build, or of repo. The
    result is the differences between that system and the sets of the build.
    With with_ports, the files of the ports replace those of the sets, as in
    make()."""
    _, sets = last_build(cfg, arch, smp)
    expected, ported = read_sets(sets), set()
    if with_ports:
        with tempfile.TemporaryDirectory(dir=cfg.state) as stage:
            _, files, _ = read_ports(cfg, expected, Path(stage), 0)
        ported = {e.path for entries in files.values() for e in entries}
    repo = repo or repository(cfg, arch, smp)
    rules = parse_rules((cfg.repo / RULES).read_text())
    out = run_pkg(cfg, INSTALL.format(repo=repo) + """
$P install -q """ + " ".join(all_packages(repo)) + """
cd /tmp/root
$P query -a '%Fp' | sed 's/^/owned /'
find . -type f -printf 'mode %m %P\\n' -o -type l -printf 'link %l %P\\n'
find . -type f -print0 | xargs -0 sha256sum | sed 's/^/sum /'
""", [repo], ABI[arch], root=True)
    found = {}
    owned = set()
    for line in out.splitlines():
        kind, _, rest = line.partition(" ")
        if kind == "owned":
            owned.add(rest.lstrip("/"))
        else:
            value, _, path = rest.partition(" ")
            found.setdefault(path.strip().removeprefix("./"), {})[kind] = value
    problems = []
    for path, entry in expected.items():
        if entry.kind == "dir" or (path not in ported and rules.package_of(path) is None):
            continue
        want = ({"link": entry.data} if entry.kind == "link"
                else {"mode": f"{entry.mode:o}", "sum": entry.data})
        if path not in owned:
            problems.append(f"{path}: no package installed it")
        elif found.get(path) != want:
            problems.append(f"{path}: {found.get(path)}, not {want}")
    return problems
