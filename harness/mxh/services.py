"""Builds that compile only the kernel and the services.

A full build goes through the complete source tree, also when nothing in
userland changed. After a full build that was successful, the harness writes
a record (<obj>/.mxh-full-build.json): the contents of the sources, the
options, and the files of the kernel and the services that the rest of the
system uses (for example minix/kernel/proc.h in libsys). A later build with
the same options goes only to the directories of the kernel and the services
if all files that changed after the full build are C or assembler files of
these directories that the rest of the system does not use. For all other
changes, the harness makes a full build.
"""

import hashlib
import json
import os
import subprocess
from pathlib import Path

from . import cache
from .config import Config

RECORD = ".mxh-full-build.json"
# The directories of the kernel and the services, in the order of the build:
# the boot RAM disk in minix/drivers contains services of the others.
DIRS = ("minix/kernel", "minix/fs", "minix/net", "minix/servers", "minix/drivers")
# Other files (makefiles, configuration files) can change the file lists or
# go to a different place in the system.
SUFFIXES = (".c", ".h", ".S", ".s")
# The files of SUFFIXES that contain code, not declarations.
CODE_SUFFIXES = (".c", ".S", ".s")
# These files have no effect on the system.
NO_EFFECT = ("harness/", "docs/")
# Directories of <obj> without dependency files of the system.
SKIP = ("tooldir", "destdir", "releasedir", "work", cache.CC_DIR)


def in_services(path: str) -> bool:
    return path.startswith(tuple(d + "/" for d in DIRS))


def used_by_userland(repo: Path, obj: Path) -> list[str]:
    """The files of DIRS that the rest of the system uses, from the
    dependency files that the compiler wrote."""
    names = tuple(d.rsplit("/", 1)[1] + "/" for d in DIRS)
    prefix = f"{repo}/"
    used = set()
    for top, dirs, files in os.walk(obj):
        rel = os.path.relpath(top, obj)
        if rel == ".":
            dirs[:] = [d for d in dirs if not d.startswith(SKIP)]
        elif rel in DIRS:
            dirs.clear()
            continue
        for name in files:
            if not name.endswith(".d") and name != ".depend":
                continue
            text = Path(top, name).read_text(errors="replace")
            for word in set(text.split()):
                if any(n in word for n in names):
                    path = os.path.normpath(os.path.join(top, word))
                    if path.startswith(prefix) and in_services(path[len(prefix):]):
                        used.add(path[len(prefix):])
    return sorted(used)


def _wrapper_id(obj: Path) -> str:
    """A hash of the make command of obj. build.sh writes the options into it."""
    digest = hashlib.sha256()
    for path in sorted((obj / "tooldir" / "bin").glob("nbmake-*")):
        digest.update(path.read_bytes())
    return digest.hexdigest()


def options_id(obj: Path, options: dict) -> str:
    """A hash of all but the sources that a full build uses."""
    # STRIP and the other variables of the cache contain only paths of obj.
    data = [options, cache.read_stamp(obj / "tooldir"), _wrapper_id(obj)]
    return hashlib.sha256(json.dumps(data, sort_keys=True).encode()).hexdigest()


def full_build_needed(cfg: Config, obj: Path, options: dict, sources: str) -> str | None:
    """Tell why the build needs all directories. None: the kernel and the
    services are sufficient. sources is the result of cache.source_tree()."""
    try:
        record = json.loads((obj / RECORD).read_text())
    except (FileNotFoundError, json.JSONDecodeError):
        return "no complete build in this object directory"
    if not cache.read_stamp(obj / "tooldir"):
        return "the tools do not come from the cache"
    if record["options"] != options_id(obj, options):
        return "the options or the tools changed"
    diff = subprocess.run(["git", "-C", str(cfg.repo), "diff", "--name-only", "--no-renames",
                           "-z", record["sources"], sources], capture_output=True, text=True)
    if diff.returncode != 0:
        return "git does not have the sources of the last complete build"
    used = set(record["used_by_userland"])
    for path in filter(None, diff.stdout.split("\0")):
        if path.startswith(NO_EFFECT):
            continue
        if not in_services(path) or not path.endswith(SUFFIXES):
            return f"{path} changed"
        if path in used:
            return f"{path} changed, and userland uses it"
    return None


def forget(obj: Path) -> None:
    """Delete the record: a full build starts."""
    (obj / RECORD).unlink(missing_ok=True)


def remember(cfg: Config, obj: Path, options: dict, sources: str) -> None:
    """Write the record of a full build that was successful. sources is the
    state before the build: if a file changed during the build, it is not
    known which contents the build used."""
    if not cache.read_stamp(obj / "tooldir"):
        return
    if cache.source_tree(cfg) != sources:
        print("mxh: the sources changed during the build: the next build is a complete build")
        return
    record = {"sources": sources, "options": options_id(obj, options),
              "used_by_userland": used_by_userland(cfg.repo, obj)}
    temp = obj / (RECORD + ".new")
    temp.write_text(json.dumps(record, indent=1) + "\n")
    temp.replace(obj / RECORD)


# The directory of the boot RAM disk. It takes programs from the object
# directories of other places: PROGRAMS, with the place dir.PROGRAM.
RAMDISK = "minix/drivers/storage/ramdisk"


def commands(obj: Path, arch: str, jobs: int, prebuilt: bool = False) -> str:
    """The shell commands that build and install the kernel and the services,
    and make the boot modules and the sets. These are the steps of
    'build.sh release' without the other directories. With prebuilt, the
    destination directory comes from packages (prebuilt.py): see
    prebuilt_steps()."""
    make = f"{obj}/tooldir/bin/nbmake-{arch} -j {jobs}"
    steps = [f"{make} -C distrib/sets clean_METALOG"]
    if prebuilt:
        steps += prebuilt_steps(make)
    steps += [f"{make} -C {d} {target}" for target in ("dependall", "install") for d in DIRS]
    steps += [f"{make} -C releasetools do-hdboot"]
    if prebuilt:
        steps += [f"{make} -C minix/man makedb"]
    steps += [f"{make} -C distrib/sets makesetfiles",
              f"{make} -C etc release DISTRIBUTION_DONE=1"]
    return " && ".join(steps)


# The places of the boot image and of the boot RAM disk that take programs
# from object directories, and the make variable that gives the programs.
PROGRAM_USERS = ((RAMDISK, "${PROGRAMS:@p@${PROGROOT}/${dir.${p}}/${p}@}"),
                 ("releasetools", "${PROGRAMS}"))


def prebuilt_steps(make: str) -> list[str]:
    """The steps of a full build that a destination directory from packages
    did not get: the object directories of DIRS, the directories of the
    system and the obsolete-file lists with their METALOG entries. Also the
    programs outside DIRS that the boot image and the boot RAM disk take from
    object directories: they did not change, so the installed programs are
    copied there."""
    steps = [f"{make} -C {d} obj" for d in (*DIRS, "etc", "minix/man")]
    steps += [f"{make} -C etc/mtree distrib-dirs", f"{make} -C etc install-obsolete-lists"]
    services = "|".join(f"*/{d}/*" for d in DIRS)
    for place, variable in PROGRAM_USERS:
        # For each file ROOT/DIR/NAME: make -C DIR gives its installed path.
        steps.append(
            f"root=$({make} -C {RAMDISK} -V PROGROOT) && "
            f"for f in $({make} -C {place} -V '{variable}'); do "
            f"case $f in {services}) continue ;; esac; "
            f"d=${{f#$root/}}; d=${{d#/}}; d=${{d%/*}}; n=${{f##*/}}; "
            f"prog=$({make} -C $d -V PROG); "
            f"mkdir -p ${{f%/*}} && "
            f"cp \"$({make} -C $d -V '${{DESTDIR}}${{BINDIR}}')/${{prog:-$n}}\" $f "
            f"|| exit 1; done")
    return steps
