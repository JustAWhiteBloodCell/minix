"""Images for people: 'mxh share'.

An image that a person uses must stay, because the changes of the person are
in the file. Thus each image has a name of its own, with the date and the
commit, in a directory that no build writes to. For each kind of image there
is a link with a constant name to the latest good image: an image of a commit
of master that passed its boot test.

If 'mxh build packages' made the packages of the same build, the images come
from the packages: the system then has the database of pkg, and
minix-update(8) can update it from the repository of MINIX-CS.
"""

import datetime
import json
import os
import subprocess
from pathlib import Path

from . import build, packages, suites, turns
from .config import Config, HarnessError

# The end of the file name for each kind of image.
KINDS = {"qcow2": ".qcow2", "usb": "-usb.img"}
MASTER = "origin/master"


def directory(cfg: Config) -> Path:
    """MXH_IMAGES, or "minix-images" beside the main checkout."""
    if "MXH_IMAGES" in os.environ:
        return Path(os.environ["MXH_IMAGES"]).resolve()
    common = build.git(cfg, "rev-parse", "--path-format=absolute", "--git-common-dir")
    main = Path(common).parent if common.endswith("/.git") else cfg.repo
    return main.parent / "minix-images"


def is_on_master(cfg: Config, revision: str) -> bool:
    return subprocess.run(["git", "-C", str(cfg.repo), "merge-base", "--is-ancestor",
                           revision, MASTER], capture_output=True).returncode == 0


def keep(image: Path, target_dir: Path, base: str, end: str) -> Path:
    """Copy an image to a new file with a name that no file has."""
    number = 1
    while True:
        target = target_dir / f"{base}{'' if number == 1 else f'-{number}'}{end}"
        try:
            with open(target, "xb"):
                break
        except FileExistsError:
            number += 1
    try:
        subprocess.run(["cp", "--reflink=auto", "--sparse=always", str(image), str(target)],
                       check=True)
    except BaseException:
        target.unlink()
        raise
    return target


def move_link(link: Path, target: Path) -> None:
    """Point a link at a file in its directory. Never replace a real file."""
    if link.exists() and not link.is_symlink():
        raise HarnessError(f"{link} is a file, not a link: give it a different name")
    new = link.with_name(f".{link.name}.{os.getpid()}")
    new.symlink_to(target.name)
    new.replace(link)


def packages_of_build(cfg: Config, record: dict) -> bool:
    """True if the repository of the packages has the packages of the build
    with this record (the record that 'mxh build packages' wrote)."""
    path = packages.repository(cfg, "amd64", True) / build.RECORD
    try:
        return json.loads(path.read_text()) == record
    except (FileNotFoundError, json.JSONDecodeError):
        return False


def share(cfg: Config, kinds: list[str]) -> int:
    """Make, keep and boot the images of the last build. Return the number of
    images that did not pass."""
    for kind in kinds:
        if kind not in KINDS:
            raise HarnessError(f"unknown kind of image '{kind}': use {' or '.join(KINDS)}")
    target_dir = directory(cfg)
    target_dir.mkdir(parents=True, exist_ok=True)
    kept = []
    with turns.build_turn(cfg, "mxh share"):
        path = build.obj_dir(cfg, "amd64", True) / build.RECORD
        if not path.is_file():
            raise HarnessError("no complete build: run 'mxh build --arch amd64 --smp' "
                               "(with --x11 for X11) first")
        record = json.loads(path.read_text())
        x11 = record["x11"]
        name = f"minix-cs{build.flavor('amd64', True)}{'-x11' if x11 else ''}"
        base = f"{name}-{datetime.date.today():%Y%m%d}-{record['revision'][:9]}" \
               f"{'-dirty' if record['dirty'] else ''}"
        from_packages = packages_of_build(cfg, record)
        if not from_packages:
            print("mxh: the packages are not of this build: the images come from the sets, "
                  "and minix-update cannot update them")
        for kind in kinds:
            if kind == "usb":
                image = build.usb_image(cfg, arch="amd64", smp=True, x11=x11,
                                        from_packages=from_packages)
            else:
                image = build.qcow2_image(cfg, arch="amd64", smp=True, x11=x11,
                                          image_only=True, from_packages=from_packages)
            kept.append((keep(image, target_dir, base, KINDS[kind]), kind))

    failures = 0
    for image, kind in kept:
        print(f"mxh: boot test of {image}")
        if not suites.share_boot(cfg, image, kind == "usb", x11, from_packages):
            failures += 1
            print(f"mxh: {image} failed its boot test: the link does not move")
        elif record["dirty"] or not is_on_master(cfg, record["revision"]):
            print(f"mxh: {image} is not a build of {MASTER}: the link does not move")
        else:
            link = target_dir / f"{name}{KINDS[kind]}"
            move_link(link, image)
            print(f"mxh: {link} -> {image.name}")
    return failures
