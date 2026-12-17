"""Paths and settings of the harness.

All state lives below one directory (MXH_STATE, default <repo>/.mxh), so each
git worktree has its own builds and nodes.
"""

import os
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


def load() -> Config:
    repo = _repo_root()
    return Config(
        repo=repo,
        state=Path(os.environ.get("MXH_STATE", repo / ".mxh")).resolve(),
        jobs=int(os.environ.get("MXH_JOBS", os.cpu_count() or 1)),
        memory_mb=int(os.environ.get("MXH_MEMORY_MB", "1024")),
        container_image=os.environ.get("MXH_CONTAINER", "localhost/mxh-build:1"),
    )
