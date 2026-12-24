"""Builds from published packages ('mxh build --prebuilt').

A new checkout has no object directory: its first build is a full build
(30 to 60 minutes). The CI publishes the packages of each build of master
that passed the tests (docs/packaging.md, "Hosting"). If only the kernel and
the services changed after the commit of a published release, the harness
installs the packages of that release as the destination directory of the
build, builds the kernel, the services and the programs of the boot RAM
disk, and makes the image as after a full build.

The rules are those of services.py, with one more: a changed header gives a
full build, because the harness does not know which programs of the release
include it.
"""

import html.parser
import json
import shutil
import subprocess
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

from . import build, packages, services
from .config import Config, HarnessError

# The web server of the published packages (harness/ci/publish).
DEFAULT_URL = "http://10.2.0.80:8081"
# These files change only the packages, not the files of the build.
NO_EFFECT = ("distrib/packages/",)
# A release can have the packages of a build with different options.
SAME = ("x11",)


class _Links(html.parser.HTMLParser):
    """The links of a directory listing of a web server."""

    def __init__(self):
        super().__init__()
        self.links: list[str] = []

    def handle_starttag(self, tag, attrs):
        if tag == "a":
            self.links += [urllib.parse.unquote(v) for k, v in attrs if k == "href" and v]


def _get(url: str) -> bytes:
    if "://" not in url:
        return Path(url).read_bytes()
    with urllib.request.urlopen(url, timeout=60) as answer:
        return answer.read()


def _listing(url: str) -> list[str]:
    """The names in a directory: a directory of the web server, or a local
    directory. A directory name ends in "/"."""
    if "://" not in url:
        return sorted(p.name + ("/" if p.is_dir() else "") for p in Path(url).iterdir())
    parser = _Links()
    parser.feed(_get(url + "/").decode(errors="replace"))
    return [link for link in parser.links if "/" not in link.rstrip("/") and
            not link.startswith(("?", "."))]


def _is_ancestor(cfg: Config, commit: str) -> bool:
    return subprocess.run(["git", "-C", str(cfg.repo), "merge-base", "--is-ancestor",
                           commit, "HEAD"], capture_output=True).returncode == 0


def find_release(cfg: Config, url: str, arch: str, smp: bool,
                 x11: bool) -> tuple[str, dict]:
    """The newest release of url whose commit is in the history of HEAD and
    that has the packages of a build with the same options. Return the URL of
    the release and the record of its build."""
    root = f"{url.rstrip('/')}/{arch}"
    try:
        names = sorted((n.rstrip("/") for n in _listing(root) if n.endswith("/")),
                       reverse=True)
    except (OSError, urllib.error.URLError) as error:
        raise HarnessError(f"cannot read the releases in {root}: {error}") from error
    for name in names:
        if name == packages.LATEST or name.endswith(packages.PART):
            continue
        try:
            record = json.loads(_get(f"{root}/{name}/{build.RECORD}"))
        except (OSError, urllib.error.URLError, json.JSONDecodeError):
            continue  # a release without the record of its build
        if record.get("dirty") or any(record.get(k) != v for k, v in
                                      zip(SAME, (x11,))):
            continue
        if record.get("smp", smp) != smp:
            continue
        if _is_ancestor(cfg, record["revision"]):
            return f"{root}/{name}", record
    raise HarnessError(f"no release in {root} has a commit in the history of HEAD "
                       f"and the options of this build (x11={x11})")


def full_build_reason(cfg: Config, commit: str) -> str | None:
    """Tell why the changes after commit need a full build. None: the kernel
    and the services are sufficient."""
    diff = subprocess.run(["git", "-C", str(cfg.repo), "diff", "--name-only", "--no-renames",
                           "-z", commit], capture_output=True, text=True)
    if diff.returncode != 0:
        return f"git cannot compare with {commit}"
    return reason_for(filter(None, diff.stdout.split("\0")))


def reason_for(paths) -> str | None:
    """Tell why changes of the files paths need a full build, or None."""
    for path in paths:
        if path.startswith((*services.NO_EFFECT, *NO_EFFECT)):
            continue
        if not services.in_services(path) or not path.endswith(services.CODE_SUFFIXES):
            return f"{path} changed"
    return None


def fetch(url: str, dest: Path) -> int:
    """Copy the packages and the catalogue of the release url to dest.
    Return the number of packages."""
    shutil.rmtree(dest, ignore_errors=True)
    dest.mkdir(parents=True)
    names = [n for n in _listing(url) if not n.endswith("/")]
    for name in names:
        (dest / name).write_bytes(_get(f"{url}/{name}"))
    count = sum(n.endswith(".pkg") and n.startswith("minix-") for n in names)
    if not count or not (dest / "packagesite.pkg").is_file():
        raise HarnessError(f"no packages in {url}")
    return count


def metalog(spec: Path, system: Path) -> str:
    """The METALOG of the build (the owners and modes of the files of the
    destination directory) from the specification of install_root(): the
    sets take the owners and modes from it."""

    def names(file: str) -> dict[str, str]:
        text = (system / "etc" / file).read_text()
        return {f[2]: f[0] for f in (line.split(":") for line in text.splitlines()) if len(f) > 2}

    users, groups = names("passwd"), names("group")
    out = []
    for line in spec.read_text().splitlines():
        words = []
        for word in line.split():
            key, _, value = word.partition("=")
            # An ID without a name stays a number.
            if key == "uid" and value in users:
                word = f"uname={users[value]}"
            elif key == "gid" and value in groups:
                word = f"gname={groups[value]}"
            words.append(word)
        out.append(" ".join(words))
    return "\n".join(out) + "\n"


def prepare_destdir(cfg: Config, obj: Path, arch: str, smp: bool, url: str) -> None:
    """Install the packages of the release url as the destination directory
    of obj, with its METALOG."""
    repo = obj / "prebuilt"
    count = fetch(url, repo)
    print(f"mxh: installing {count} packages of {url}")
    work = obj / "prebuilt-root"
    packages.install_root(cfg, arch, smp, work, repo=repo)
    destdir = obj / f"destdir.{arch}"
    shutil.rmtree(destdir, ignore_errors=True)
    (work / "system").rename(destdir)
    # The database of pkg is not a part of the sets.
    shutil.rmtree(destdir / "var" / "db" / "pkg", ignore_errors=True)
    spec = "".join(line for line in (work / "spec").read_text().splitlines(True)
                   if not line.startswith("./var/db/pkg"))
    (work / "spec").write_text(spec)
    (destdir / "METALOG").write_text(metalog(work / "spec", destdir))
    shutil.rmtree(work)
