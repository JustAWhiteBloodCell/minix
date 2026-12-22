"""Tests of the decision to build only the kernel and the services."""

import json
import subprocess
import tempfile
import unittest
from pathlib import Path

from mxh import cache, config, services

FILES = {"minix/kernel/proc.c": "1", "minix/kernel/proc.h": "1", "minix/kernel/clock.h": "1",
         "minix/kernel/Makefile": "1", "minix/drivers/usb/usbd/usbd.conf": "1",
         "minix/include/minix/ipc.h": "1", "minix/lib/libsys/sef.c": "1",
         "bin/ls/ls.c": "1", "share/mk/bsd.prog.mk": "1", "harness/README.md": "1"}


class ServicesTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.repo = Path(tmp.name) / "src"
        for path, text in {**FILES, ".gitignore": ".mxh\n"}.items():
            self.write(path, text)
        for args in (["init", "-q"], ["add", "."],
                     ["-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "1"]):
            subprocess.run(["git", "-C", str(self.repo), *args], check=True)
        self.cfg = config.Config(self.repo, self.repo / ".mxh", 1, 1024, "x",
                                 Path(tmp.name) / "cache")
        self.obj = self.cfg.state / "obj"
        self.object("tooldir/bin/nbmake-amd64", "make")
        self.object(f"tooldir/{cache.STAMP}", json.dumps({"key": "k", "id": "i"}))
        # libsys uses a header of the kernel, with a path that is not normal.
        self.object("minix/lib/libsys/sef.d",
                    f"sef.o: \\\n  {self.repo}/minix/lib/libsys/../../kernel/proc.h \\\n")
        self.object("minix/kernel/proc.d", f"proc.o: {self.repo}/minix/kernel/clock.h\n")
        self.flags = {"smp": True}
        self.full_build()

    def write(self, path: str, text: str) -> None:
        (self.repo / path).parent.mkdir(parents=True, exist_ok=True)
        (self.repo / path).write_text(text)

    def object(self, path: str, text: str) -> None:
        (self.obj / path).parent.mkdir(parents=True, exist_ok=True)
        (self.obj / path).write_text(text)

    def full_build(self) -> None:
        services.remember(self.cfg, self.obj, self.flags, cache.source_tree(self.cfg))

    def reason(self, flags: dict | None = None) -> str | None:
        return services.full_build_needed(self.cfg, self.obj, flags or self.flags,
                                          cache.source_tree(self.cfg))

    def test_a_change_of_a_service_does_not_need_a_full_build(self):
        self.assertIsNone(self.reason())
        for path in ("minix/kernel/proc.c", "minix/kernel/clock.h", "harness/README.md"):
            self.write(path, "2")
        self.assertIsNone(self.reason())

    def test_a_change_that_userland_can_see_needs_a_full_build(self):
        for path in ("minix/kernel/proc.h", "minix/include/minix/ipc.h",
                     "minix/lib/libsys/sef.c", "bin/ls/ls.c", "share/mk/bsd.prog.mk",
                     "minix/kernel/Makefile", "minix/drivers/usb/usbd/usbd.conf"):
            with self.subTest(path):
                self.write(path, "2")
                self.assertIn(path, self.reason() or "")
                self.write(path, FILES[path])
                self.assertIsNone(self.reason())

    def test_new_and_deleted_files_count(self):
        self.write("bin/ls/new.h", "1")
        self.assertIn("bin/ls/new.h", self.reason() or "")
        (self.repo / "bin/ls/new.h").unlink()
        (self.repo / "bin/ls/ls.c").unlink()
        self.assertIn("bin/ls/ls.c", self.reason() or "")

    def test_a_commit_does_not_hide_a_change(self):
        self.write("bin/ls/ls.c", "2")
        subprocess.run(["git", "-C", str(self.repo), "-c", "user.name=t", "-c", "user.email=t@t",
                        "commit", "-qam", "2"], check=True)
        self.assertIn("bin/ls/ls.c", self.reason() or "")

    def test_other_options_or_tools_need_a_full_build(self):
        self.assertIsNotNone(self.reason({"smp": False}))
        self.object("tooldir/bin/nbmake-amd64", "make with X11")
        self.assertIsNotNone(self.reason())

    def test_a_full_build_that_did_not_end_leaves_no_record(self):
        services.forget(self.obj)
        self.assertIsNotNone(self.reason())

    def test_a_change_during_the_full_build_gives_no_record(self):
        services.forget(self.obj)
        before = cache.source_tree(self.cfg)
        self.write("bin/ls/ls.c", "2")
        services.remember(self.cfg, self.obj, self.flags, before)
        self.assertIsNotNone(self.reason())


if __name__ == "__main__":
    unittest.main()
