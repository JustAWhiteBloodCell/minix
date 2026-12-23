"""The build cache: results that all checkouts of this repository share.

The cache holds three things:

tools/      The build tools (cross compiler, nbmake, image tools), ready to
            use. The key of an entry is a hash of the build container and of
            the contents of the source files of the tools
            (harness/build/tool-sources.txt). mxh builds an entry from a copy
            of these files only: a tool that uses a file that is not in the
            list does not compile, thus the key covers all inputs.
ccache/     The compiler cache (ccache). Its key is the preprocessed source,
            the options and the compiler. Thus a file compiles again when a
            header that it uses changes.
distfiles/  The source archives that the fetch.sh scripts download.

Each object directory gets its own copy of the tools (<obj>/tooldir). A
build in one checkout thus cannot change the tools of a different checkout.
"""

import contextlib
import dataclasses
import fcntl
import hashlib
import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

from .config import Config, HarnessError

# The names of the files that the fetch.sh scripts download: archives, and the
# patches of bash.
ARCHIVES = ("*.tar.*", "bash52-[0-9][0-9][0-9]")
# The file in <obj>/tooldir that tells which cache entry it is a copy of.
STAMP = ".mxh-tools.json"
# The directory of a tools build in the container. The tools contain the paths
# of their build. With the same path for each build, the same sources give
# the same programs, in all checkouts.
TOOLS_WORK = "/mxh-tools"
# The compilers that run through ccache, and the name of their directory in obj.
CC_DIR = "ccache-bin"
COMPILERS = ("clang", "clang++")
CCACHE_SIZE = "30G"
# Debian puts links here from the names of the host compilers to ccache.
CCACHE_PATH = "/usr/lib/ccache:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
# The debug information gives this path for the source tree, in all checkouts.
DEBUG_SOURCE_DIR = "/usr/src"


@contextlib.contextmanager
def _lock(path: Path):
    """Hold an exclusive lock on path. The lock ends with the process."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w") as f:
        fcntl.flock(f, fcntl.LOCK_EX)
        yield


def _git(cfg: Config, *args: str, env: dict | None = None, data: str | None = None) -> str:
    result = subprocess.run(["git", "-C", str(cfg.repo), *args], input=data, env=env,
                            capture_output=True, text=True)
    if result.returncode != 0:
        raise HarnessError(f"git {args[0]} failed: {result.stderr.strip()}")
    return result.stdout


# --- Tools --------------------------------------------------------------------

def tool_sources(cfg: Config) -> list[str]:
    """The paths of harness/build/tool-sources.txt, and the Makefile.inc of
    each directory above them. Makefiles include that file if it is there: a
    build without it does not fail, but can give different tools."""
    lines = (cfg.containerfile_dir / "tool-sources.txt").read_text().splitlines()
    paths = dict.fromkeys(line for line in lines if line and not line.startswith("#"))
    for path in list(paths):
        for parent in Path(path).parents:
            if (cfg.repo / parent / "Makefile.inc").is_file():
                paths[str(parent / "Makefile.inc")] = None
    return list(paths)


@contextlib.contextmanager
def _source_index(cfg: Config, paths: list[str]):
    """A temporary git index with the files of paths as they are in the
    checkout, also those that are not committed. Give its environment."""
    with tempfile.TemporaryDirectory(prefix="mxh-index-") as tmp:
        env = {**os.environ, "GIT_INDEX_FILE": str(Path(tmp) / "index")}
        real = Path(_git(cfg, "rev-parse", "--path-format=absolute", "--git-path", "index").strip())
        if real.is_file():
            shutil.copy2(real, env["GIT_INDEX_FILE"])  # git then hashes only changed files
        _git(cfg, "add", "-A", "--", *paths, env=env)
        yield env


def source_tree(cfg: Config, repo: Path | None = None) -> str:
    """The git tree of the checkout (or of repo) as it is, also the files that are not
    committed. Files that git ignores are not in it."""
    cfg = dataclasses.replace(cfg, repo=repo or cfg.repo)
    with _source_index(cfg, ["."]) as env:
        return _git(cfg, "write-tree", env=env).strip()


def tools_key(container: str, arch: str, listing: str) -> str:
    """The key of the tools for arch. listing is the output of 'git ls-files -s'."""
    return hashlib.sha256("\0".join([container, arch, listing]).encode()).hexdigest()[:16]


def _tools_id(tooldir: Path) -> str:
    """A hash of the programs of the tools, without the scripts that build.sh
    writes for one object directory (nbmake-<arch>)."""
    digest = hashlib.sha256()
    for path in sorted((tooldir / "bin").iterdir()):
        if path.is_file() and not path.name.startswith("nbmake-"):
            digest.update(path.name.encode() + b"\0")
            digest.update(hashlib.sha256(path.read_bytes()).digest())
    return digest.hexdigest()[:16]


def _build_tools(cfg: Config, run, container: str, arch: str, env: dict, listing: str,
                 entry: Path, log: Path) -> None:
    """Build the tools for arch and put them in the cache as entry."""
    # A build that was interrupted can leave a container that still runs: do
    # not use its directory again.
    for old in entry.parent.glob(entry.name + ".work-*"):
        shutil.rmtree(old, ignore_errors=True)
    work = Path(tempfile.mkdtemp(prefix=entry.name + ".work-", dir=entry.parent))
    src = work / "src"
    src.mkdir()
    names = "".join(line.split("\t", 1)[1] + "\0" for line in listing.split("\0") if line)
    _git(cfg, "checkout-index", "-z", "--stdin", f"--prefix={src}/", env=env, data=names)
    restore_distfiles(cfg, src)
    print(f"mxh: building the {arch} tools for the cache (log: {log})")
    run(cfg, ["sh", "build.sh", "-j", str(cfg.jobs), "-m", arch, "-O", f"{TOOLS_WORK}/obj",
              "-T", f"{TOOLS_WORK}/tooldir", "-U", "-u", "tools"],
        {"PATH": CCACHE_PATH, **_ccache_env(cfg, container, Path(TOOLS_WORK))},
        log, mounts={work: TOOLS_WORK}, workdir=f"{TOOLS_WORK}/src")
    save_distfiles(cfg, src)
    tooldir = work / "tooldir"
    (tooldir / STAMP).write_text(json.dumps(
        {"key": entry.name, "id": _tools_id(tooldir)}) + "\n")
    tooldir.rename(entry)
    shutil.rmtree(work, ignore_errors=True)


def read_stamp(tooldir: Path) -> dict:
    """Which cache entry tooldir is a copy of. Empty if it does not come from the cache."""
    try:
        return json.loads((tooldir / STAMP).read_text())
    except FileNotFoundError:
        return {}


def _relocate(copy: Path, tooldir: Path) -> None:
    """Replace the path of the tools build in the scripts and the other text
    files of copy with tooldir. The programs find their files relative to
    their own path, from their options (nbfile) or from the environment (nblex:
    M4, install: STRIP)."""
    old, new = f"{TOOLS_WORK}/tooldir".encode(), str(tooldir).encode()
    for path in copy.rglob("*"):
        if path.is_symlink() or not path.is_file():
            continue
        data = path.read_bytes()
        if old in data and b"\0" not in data:
            stat = path.stat()
            path.chmod(stat.st_mode | 0o200)
            path.write_bytes(data.replace(old, new))
            path.chmod(stat.st_mode)
            os.utime(path, ns=(stat.st_atime_ns, stat.st_mtime_ns))


def install_tools(entry: Path, obj: Path) -> None:
    """Make <obj>/tooldir a copy of entry.

    Make does not know that an object depends on the compiler. Thus, when the
    programs of the tools are different from those of the last build, delete
    all that the old tools made. The compiler cache has no results of the new
    compiler for the old one, and the reverse.
    """
    tooldir = obj / "tooldir"
    old, new = read_stamp(tooldir), read_stamp(entry)
    if old and old["id"] != new["id"]:
        print(f"mxh: the build tools changed: deleting the objects in {obj}")
        for path in obj.iterdir():
            if path.is_dir() and not path.is_symlink():
                shutil.rmtree(path)
            else:
                path.unlink()
    temp = obj / "tooldir-new"
    shutil.rmtree(temp, ignore_errors=True)
    obj.mkdir(parents=True, exist_ok=True)
    # A reflink copy is instant on file systems that support it.
    subprocess.run(["cp", "-a", "--reflink=auto", str(entry), str(temp)], check=True)
    # build.sh makes this script for each object directory.
    for wrapper in (temp / "bin").glob("nbmake-*"):
        wrapper.unlink()
    _relocate(temp, tooldir)
    # build.sh makes nbmake again if it is older than its sources.
    os.utime(temp / "bin" / "nbmake")
    shutil.rmtree(tooldir, ignore_errors=True)
    temp.rename(tooldir)


def ensure_tools(cfg: Config, run, container: str, obj: Path, arch: str) -> bool:
    """Put the tools for arch in <obj>/tooldir, from the cache if it has them.

    run is build.run_in_container. Return False if the object directory has
    tools of its own that did not come from the cache: build.sh then keeps
    them up to date.
    """
    tooldir = obj / "tooldir"
    if not read_stamp(tooldir) and any(obj.glob("tooldir*/bin")):
        return False
    with _source_index(cfg, tool_sources(cfg)) as env:
        listing = _git(cfg, "ls-files", "-s", "-z", "--", *tool_sources(cfg), env=env)
        key = tools_key(container, arch, listing)
        entry = cfg.cache / "tools" / f"{arch}-{key}"
        if read_stamp(tooldir).get("key") == entry.name:
            return True
        # A second build that needs the same tools waits here for the first.
        with _lock(entry.with_name(entry.name + ".lock")):
            if not (entry / STAMP).is_file():
                log = cfg.state / f"tools-{arch}.log"
                log.unlink(missing_ok=True)
                _build_tools(cfg, run, container, arch, env, listing, entry, log)
            print(f"mxh: build tools {entry.name} from the cache")
            install_tools(entry, obj)
    return True


# --- Compiler cache -----------------------------------------------------------

def _ccache_env(cfg: Config, compiler_id: str, base: Path) -> dict[str, str]:
    """The settings of ccache. compiler_id stands for the compiler in the key:
    the date of the compiler (the default of ccache) is not sufficient.
    Paths below base are relative in the key, thus all checkouts share it."""
    (cfg.cache / "ccache").mkdir(parents=True, exist_ok=True)
    return {"CCACHE_DIR": str(cfg.cache / "ccache"), "CCACHE_BASEDIR": str(base),
            "CCACHE_COMPILERCHECK": f"string:{compiler_id}", "CCACHE_MAXSIZE": CCACHE_SIZE}


def _write_command(path: Path, line: str) -> None:
    """Make path a shell script with one command, if it is not that already."""
    text = f"#!/bin/sh\n{line}\n"
    if not path.is_file() or path.read_text() != text:
        path.write_text(text)
        path.chmod(0o755)


def compiler_env(cfg: Config, container: str, obj: Path, tooldir: Path,
                 triplet: str) -> dict[str, str]:
    """Make the commands that run the cross compilers through ccache, and
    return the environment of a build that uses them (TOOL_CC_DIR).

    The commands also replace the path of the checkout in the debug
    information and in __FILE__: the objects of all checkouts are then the
    same. ccache does not know the option for __FILE__, and would put its
    value in the key. Thus ccache runs a second script, which adds the option.
    """
    directory = obj / CC_DIR
    mapped = directory / "mapped"
    mapped.mkdir(parents=True, exist_ok=True)
    for name in COMPILERS:
        _write_command(mapped / f"{triplet}{name}",
                       f"exec {tooldir}/bin/{triplet}{name} "
                       f"-ffile-prefix-map={cfg.repo}={DEBUG_SOURCE_DIR} \"$@\"")
        _write_command(directory / f"{triplet}{name}",
                       f"exec ccache {mapped}/{triplet}{name} "
                       f"-fdebug-prefix-map={cfg.repo}={DEBUG_SOURCE_DIR} \"$@\"")
    compiler = tooldir / "bin" / f"{triplet}clang"
    identity = hashlib.sha256(compiler.read_bytes()).hexdigest()[:16]
    return {"TOOL_CC_DIR": str(directory), "PATH": CCACHE_PATH,
            "STRIP": f"{tooldir}/bin/{triplet}strip",
            # No -frandom-seed option for C++. It is a hash of paths of the
            # checkout: ccache has no result for the same file of a different
            # checkout. Clang ignores the option.
            "_CXXSEED": "",
            "LLVM_CXX_MODULES": "no",
            **_ccache_env(cfg, f"{container} {identity} {DEBUG_SOURCE_DIR}", cfg.repo)}


# --- Source archives ----------------------------------------------------------

def _archives(tree: Path, cfg: Config):
    """The archives next to the fetch.sh scripts of the checkout, in tree."""
    for script in _git(cfg, "ls-files", "--", "*/fetch.sh").splitlines():
        for pattern in ARCHIVES:
            for path in (tree / script).parent.glob(pattern):
                yield path, path.relative_to(tree)


def _copy_missing(source: Path, dest: Path) -> None:
    if not dest.exists() and dest.parent.is_dir():
        with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
            subprocess.run(["cp", "--reflink=auto", str(source), f"{tmp}/file"], check=True)
            (Path(tmp) / "file").rename(dest)


def save_distfiles(cfg: Config, tree: Path) -> None:
    """Put the archives of a build that was successful in the cache."""
    for path, name in _archives(tree, cfg):
        dest = cfg.cache / "distfiles" / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        _copy_missing(path, dest)


def restore_distfiles(cfg: Config, tree: Path) -> None:
    """Put the archives that tree does not have in tree. fetch.sh then does
    not download them."""
    cache = cfg.cache / "distfiles"
    for path, name in _archives(cache, cfg):
        _copy_missing(path, tree / name)
