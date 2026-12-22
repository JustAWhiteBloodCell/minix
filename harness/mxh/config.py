"""Paths and settings of the harness.

All state lives below one directory (MXH_STATE, default <repo>/.mxh), so each
git worktree has its own builds and nodes. All worktrees share one build
cache (MXH_CACHE, see cache.py).
"""

import os
import subprocess
from dataclasses import dataclass
from pathlib import Path

MAX_NODES = 16


class HarnessError(Exception):
    """An error that the harness reports to the user without a traceback."""


def _repo_root() -> Path:
    here = Path(__file__).resolve()
    for parent in here.parents:
        if (parent / "build.sh").is_file() and (parent / "releasetools").is_dir():
            return parent
    raise HarnessError("cannot find the MINIX source tree above " + str(here))


@dataclass(frozen=True)
class Config:
    repo: Path
    state: Path
    jobs: int
    memory_mb: int
    container_image: str
    cache: Path

    @property
    def obj(self) -> Path:
        return self.state / "obj.i386"

    @property
    def builds(self) -> Path:
        return self.state / "builds"

    @property
    def nodes(self) -> Path:
        return self.state / "nodes"

    @property
    def bench(self) -> Path:
        return self.state / "bench"

    @property
    def xsrc(self) -> Path:
        """The X11 source tree (the "xsrc" repository of MINIX)."""
        return self.state / "xsrc"

    @property
    def containerfile_dir(self) -> Path:
        return self.repo / "harness" / "build"

    @property
    def guest_dir(self) -> Path:
        return self.repo / "harness" / "guest"


def _cache_dir(repo: Path) -> Path:
    """The build cache: one for all worktrees, in the state directory of the
    main checkout."""
    if "MXH_CACHE" in os.environ:
        return Path(os.environ["MXH_CACHE"]).resolve()
    out = subprocess.run(["git", "-C", str(repo), "rev-parse", "--path-format=absolute",
                          "--git-common-dir"], capture_output=True, text=True)
    common = Path(out.stdout.strip())
    main = common.parent if out.returncode == 0 and common.name == ".git" else repo
    return main / ".mxh" / "cache"


def load() -> Config:
    repo = _repo_root()
    return Config(
        repo=repo,
        state=Path(os.environ.get("MXH_STATE", repo / ".mxh")).resolve(),
        jobs=int(os.environ.get("MXH_JOBS", os.cpu_count() or 1)),
        memory_mb=int(os.environ.get("MXH_MEMORY_MB", "1024")),
        container_image=os.environ.get("MXH_CONTAINER", "localhost/mxh-build:1"),
        cache=_cache_dir(repo),
    )
