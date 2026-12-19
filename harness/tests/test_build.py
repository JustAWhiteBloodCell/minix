"""Tests of the build commands of the harness (no container starts)."""

import os
import tempfile
import unittest
from pathlib import Path

from mxh import build


class ToolDirTest(unittest.TestCase):
    """build.sh names the tools directory after uname -r of the host. After
    an update of the host kernel, the harness must give the tools directory
    of the first build to build.sh and to the image scripts, not a new name.
    """

    def test_keeps_the_tools_of_an_older_host_kernel(self):
        with tempfile.TemporaryDirectory() as d:
            obj = Path(d)
            old = obj / "tooldir.Linux-1.0.0-1-generic-x86_64"
            (old / "bin").mkdir(parents=True)
            uname = os.uname()
            current = obj / f"tooldir.{uname.sysname}-{uname.release}-{uname.machine}"
            self.assertEqual(build.tool_dir(obj), old)
            env = build.tool_env(obj)
            self.assertEqual(env["CROSS_TOOLS"], str(old / "bin"))
            self.assertEqual(env["BUILDVARS"], f"-T {old}")
            self.assertNotIn(str(current), env.values())

    def test_new_object_directory(self):
        with tempfile.TemporaryDirectory() as d:
            obj = Path(d)
            self.assertEqual(build.tool_dir(obj), obj / "tooldir")


if __name__ == "__main__":
    unittest.main()
