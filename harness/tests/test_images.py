"""Tests of the images for people (images.py): no build, no QEMU."""

import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from mxh import build, config, images


class ShareTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        top = Path(tmp.name)
        self.repo, self.images = top / "repo", top / "images"
        self.repo.mkdir()
        self.git("init", "-q")
        self.commit("one")
        self.master = self.git("rev-parse", "HEAD")
        self.git("update-ref", "refs/remotes/origin/master", "HEAD")
        self.cfg = config.Config(repo=self.repo, state=top / "state", jobs=1, memory_mb=1,
                                 container_image="", cache=top / "cache")
        self.obj = build.obj_dir(self.cfg, "amd64", True)
        self.obj.mkdir(parents=True)
        self.source = top / "source"
        self.boots = True
        for patch in [
                mock.patch.dict("os.environ", {"MXH_IMAGES": str(self.images)}),
                mock.patch.object(build, "qcow2_image", lambda *a, **k: self.source),
                mock.patch.object(images.suites, "share_boot", lambda *a: self.boots)]:
            patch.start()
            self.addCleanup(patch.stop)

    def git(self, *args):
        return subprocess.run(["git", "-C", str(self.repo), "-c", "user.name=t",
                               "-c", "user.email=t@example.org", *args],
                              check=True, capture_output=True, text=True).stdout.strip()

    def commit(self, text):
        self.git("commit", "-q", "--allow-empty", "-m", text)

    def share(self, content, revision, dirty=False):
        self.source.write_text(content)
        (self.obj / build.RECORD).write_text(
            json.dumps({"revision": revision, "dirty": dirty, "x11": True}))
        return images.share(self.cfg, ["qcow2"])

    @property
    def link(self):
        return self.images / "minix-cs-amd64-smp-x11.qcow2"

    def files(self):
        return sorted(p for p in self.images.iterdir() if not p.is_symlink())

    def test_an_image_never_replaces_an_image(self):
        self.assertEqual(self.share("first", self.master), 0)
        first = self.link.resolve()
        self.assertIn(self.master[:9], first.name)
        first.write_text("changes of the user")
        self.assertEqual(self.share("second", self.master), 0)
        self.assertEqual(first.read_text(), "changes of the user")
        self.assertEqual(self.link.read_text(), "second")
        self.assertEqual(len(self.files()), 2)

    def test_the_link_stays_if_the_image_does_not_boot(self):
        self.share("good", self.master)
        self.boots = False
        self.assertEqual(self.share("bad", self.master), 1)
        self.assertEqual(self.link.read_text(), "good")

    def test_the_link_stays_for_a_build_that_is_not_master(self):
        self.share("good", self.master)
        self.share("dirty", self.master, dirty=True)
        self.commit("a branch")
        self.share("branch", self.git("rev-parse", "HEAD"))
        self.assertEqual(self.link.read_text(), "good")
        self.assertEqual(len(self.files()), 3)

    def test_a_file_with_the_name_of_the_link_stays(self):
        self.images.mkdir()
        self.link.write_text("a file")
        with self.assertRaises(config.HarnessError):
            self.share("new", self.master)
        self.assertEqual(self.link.read_text(), "a file")


if __name__ == "__main__":
    unittest.main()
