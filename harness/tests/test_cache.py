"""Tests of the build cache of the harness (no container starts)."""

import contextlib
import io
import subprocess
import tempfile
import threading
import time
import unittest
from pathlib import Path

from mxh import cache, config


class CacheTest(unittest.TestCase):
    """A small repository with one tool source (tools/cc.c) and one source of
    the system (kernel/main.c)."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.top = Path(tmp.name)
        self.builds = 0
        self.cfg = self.checkout("one")
        self.silent = contextlib.redirect_stdout(io.StringIO())
        self.silent.__enter__()
        self.addCleanup(self.silent.__exit__, None, None, None)

    def checkout(self, name: str) -> config.Config:
        repo = self.top / name
        for path, text in {"harness/build/tool-sources.txt": "# comment\n\ntools\n",
                           "tools/cc.c": "compiler 1", "kernel/main.c": "kernel 1"}.items():
            (repo / path).parent.mkdir(parents=True, exist_ok=True)
            (repo / path).write_text(text)
        for args in (["init", "-q"], ["add", "."],
                     ["-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "1"]):
            subprocess.run(["git", "-C", str(repo), *args], check=True)
        return config.Config(repo, repo / ".mxh", 1, 1024, "x", self.top / "cache")

    def fake_build(self, cfg, command, env, log=None, mounts=None, workdir=None):
        """In place of the container: a "compiler" with the text of its source."""
        self.builds += 1
        time.sleep(0.05)
        work = next(iter(mounts))
        self.assertFalse((work / "src" / "kernel").exists())
        (work / "tooldir" / "bin").mkdir(parents=True)
        for name, text in (("cc", (work / "src/tools/cc.c").read_text().split("//")[0]),
                           ("nbmake", "make"),
                           ("nblorder", f"NM={cache.TOOLS_WORK}/tooldir/bin/nm")):
            (work / "tooldir" / "bin" / name).write_text(text)

    def ensure(self, cfg) -> bool:
        return cache.ensure_tools(cfg, self.fake_build, "container", cfg.state / "obj", "amd64")

    def compiler(self, cfg) -> str:
        return (cfg.state / "obj" / "tooldir" / "bin" / "cc").read_text()

    def test_the_next_build_keeps_its_tools(self):
        """build.sh puts its make command (nbmake-<arch>) in the tools."""
        self.ensure(self.cfg)
        wrapper = self.cfg.state / "obj" / "tooldir" / "bin" / "nbmake-amd64"
        wrapper.write_text("make")
        self.ensure(self.cfg)
        self.assertTrue(wrapper.is_file())

    def test_a_second_checkout_does_not_build_the_tools(self):
        two = self.checkout("two")
        self.assertTrue(self.ensure(self.cfg))
        self.assertTrue(self.ensure(two))
        self.assertEqual(self.builds, 1)
        self.assertEqual(self.compiler(two), "compiler 1")

    def test_the_scripts_use_the_tools_of_their_own_copy(self):
        self.ensure(self.cfg)
        tooldir = self.cfg.state / "obj" / "tooldir"
        self.assertEqual((tooldir / "bin/nblorder").read_text(), f"NM={tooldir}/bin/nm")

    def test_two_builds_at_the_same_time_build_the_tools_once(self):
        threads = [threading.Thread(target=self.ensure, args=(cfg,))
                   for cfg in (self.cfg, self.checkout("two"))]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        self.assertEqual(self.builds, 1)

    def test_a_kernel_change_does_not_build_the_tools(self):
        self.ensure(self.cfg)
        (self.cfg.repo / "kernel/main.c").write_text("kernel 2")
        self.ensure(self.cfg)
        self.assertEqual(self.builds, 1)

    def test_a_tool_change_that_is_not_committed_builds_the_tools(self):
        self.ensure(self.cfg)
        (self.cfg.repo / "tools/cc.c").write_text("compiler 2")
        self.ensure(self.cfg)
        self.assertEqual((self.builds, self.compiler(self.cfg)), (2, "compiler 2"))
        (self.cfg.repo / "tools/new.h").write_text("a new file")
        self.ensure(self.cfg)
        self.assertEqual(self.builds, 3)

    def test_objects_of_a_different_compiler_do_not_stay(self):
        self.ensure(self.cfg)
        program = self.cfg.state / "obj" / "bin" / "sh.o"
        program.parent.mkdir()
        program.touch()
        # New sources that give the same programs: the objects are correct.
        (self.cfg.repo / "tools/cc.c").write_text("compiler 1// comment")
        self.ensure(self.cfg)
        self.assertTrue(program.exists())
        (self.cfg.repo / "tools/cc.c").write_text("compiler 2")
        self.ensure(self.cfg)
        self.assertFalse(program.exists())

    def test_tools_that_the_object_directory_made_stay(self):
        own = self.cfg.state / "obj" / "tooldir" / "bin"
        own.mkdir(parents=True)
        self.assertFalse(self.ensure(self.cfg))
        self.assertEqual(self.builds, 0)
        self.assertTrue(own.is_dir())

    def test_the_makefile_inc_above_a_tool_is_a_source(self):
        (self.cfg.containerfile_dir / "tool-sources.txt").write_text("usr.bin/m4\n")
        (self.cfg.repo / "usr.bin/m4").mkdir(parents=True)
        (self.cfg.repo / "usr.bin/Makefile.inc").touch()
        self.assertEqual(cache.tool_sources(self.cfg), ["usr.bin/m4", "usr.bin/Makefile.inc"])

    def test_archives_move_between_checkouts(self):
        two = self.checkout("two")
        for cfg in (self.cfg, two):
            (cfg.repo / "gnu").mkdir()
            (cfg.repo / "gnu/fetch.sh").write_text("curl -O http://host/make-3.tar.bz2")
            subprocess.run(["git", "-C", str(cfg.repo), "add", "gnu/fetch.sh"], check=True)
        (self.cfg.repo / "gnu/make-3.tar.bz2").write_text("archive")
        (self.cfg.repo / "other.tar.bz2").write_text("not from fetch.sh")
        cache.save_distfiles(self.cfg, self.cfg.repo)
        cache.restore_distfiles(two, two.repo)
        self.assertEqual((two.repo / "gnu/make-3.tar.bz2").read_text(), "archive")
        self.assertFalse((two.repo / "other.tar.bz2").exists())


if __name__ == "__main__":
    unittest.main()
