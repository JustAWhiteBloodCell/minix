"""Tests of the packages of the base system (packages.py): no build, no pkg."""

import io
import json
import re
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from mxh import build, config, packages

RULES = """\
ignore
	etc/mtree/set.*

package minix-ssh: SSH
	usr/bin/{ssh,ssh-*}
	etc/ssh/**

package minix-runtime: The rest
	bin/*
	usr/bin/**
	etc/**
"""


class RulesTest(unittest.TestCase):
    def test_first_rule_wins(self):
        rules = packages.parse_rules(RULES)
        for path, name in [("usr/bin/ssh", "minix-ssh"), ("usr/bin/ssh-add", "minix-ssh"),
                           ("usr/bin/sshx", "minix-runtime"), ("etc/ssh/a/b", "minix-ssh"),
                           ("etc/mtree/set.base", None)]:
            self.assertEqual(rules.package_of(path), name, path)

    def test_star_does_not_match_a_slash(self):
        with self.assertRaises(KeyError):
            packages.parse_rules(RULES).package_of("bin/a/b")

    def test_errors(self):
        for text in ["\tbin/*\n", "package Bad: x\n", "package a: x\nneeds b\n",
                     "package a: x\n\tbin/{a\n"]:
            with self.assertRaises(config.HarnessError, msg=text):
                packages.parse_rules(text)

    def test_rules_of_the_repository(self):
        text = (config._repo_root() / packages.RULES).read_text()
        rules = packages.parse_rules(text)
        for path, name in [("usr/bin/clang", "minix-clang"), ("bin/ls", "minix-runtime"),
                           ("usr/lib/libc.a", "minix-devel"), ("usr/lib/libc.so.12", "minix-libs"),
                           ("etc/openssl/cert.pem", "minix-ca-certificates"),
                           ("etc/openssl/openssl.cnf", "minix-openssl"),
                           ("service/vfs", "minix-services"), ("etc/rc", "minix-etc")]:
            self.assertEqual(rules.package_of(path), name, path)


class MakeTest(unittest.TestCase):
    """The versions of the packages. A replacement for pkg writes the files."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        top = Path(tmp.name)
        self.cfg = config.Config(repo=top / "repo", state=top / "state", jobs=1, memory_mb=1,
                                 container_image="", cache=top / "cache")
        rules = self.cfg.repo / packages.RULES
        rules.parent.mkdir(parents=True)
        rules.write_text(RULES)
        self.obj = build.obj_dir(self.cfg, "amd64", True)
        self.sets = packages.sets_dir(self.cfg, "amd64", True)
        self.sets.mkdir(parents=True)
        self.date = 0
        self.manifests = {}
        for patch in [mock.patch.object(build, "git", lambda *a: str(self.date)),
                      mock.patch.object(packages, "run_pkg", self.run_pkg)]:
            patch.start()
            self.addCleanup(patch.stop)

    def run_pkg(self, cfg, script, mounts, abi):
        if match := re.search(r"< (\S+)", script):
            script = Path(match[1]).read_text()
        for path, out in re.findall(r"-M (\S+) .* -o (\S+)", script):
            manifest = json.loads(Path(path).read_text())
            self.manifests[manifest["name"]] = manifest
            plist = Path(path).with_suffix(".plist").read_text()
            (Path(out) / f"{manifest['name']}-{manifest['version']}.pkg").write_text(plist)

    def make(self, files, date):
        self.date = date
        (self.obj / build.RECORD).write_text(json.dumps({"revision": "c" * 40, "x11": False}))
        with tarfile.open(self.sets / "minix-base.tgz", "w:gz") as tar:
            for name, (mode, data) in files.items():
                info = tarfile.TarInfo("./" + name)
                info.mode, info.uname, info.gname = mode, "root", "operator"
                info.size, info.mtime = len(data), date
                tar.addfile(info, io.BytesIO(data))
        repo = packages.make(self.cfg, "amd64", True)
        return {p.name: p.read_text() for p in repo.glob("*.pkg")}

    def test_only_a_changed_package_is_replaced(self):
        files = {"bin/ls": (0o555, b"1"), "usr/bin/ssh": (0o4555, b"1"),
                 "etc/ssh/ssh_config": (0o644, b"1")}
        first = self.make(files, 0)
        self.assertEqual(first, {
            "minix-runtime-19700101.000000.pkg": "@(root,operator,555,) /bin/ls\n",
            "minix-ssh-19700101.000000.pkg": "@(root,operator,644,) /etc/ssh/ssh_config\n"
                                             "@(root,operator,4555,) /usr/bin/ssh\n"})
        self.assertEqual(self.manifests["minix-ssh"]["config"], ["/etc/ssh/ssh_config"])
        self.assertEqual(self.make(files, 86400), first)
        files["usr/bin/ssh"] = (0o4555, b"2")
        self.assertEqual(set(self.make(files, 86400)), {
            "minix-runtime-19700101.000000.pkg", "minix-ssh-19700102.000000.pkg"})
        # The same commit, with a change that is not committed.
        files["usr/bin/ssh"] = (0o555, b"2")
        self.assertEqual(set(self.make(files, 86400)), {
            "minix-runtime-19700101.000000.pkg", "minix-ssh-19700102.000000.1.pkg"})

    def test_a_file_without_a_package_stops_the_build(self):
        with self.assertRaisesRegex(config.HarnessError, "sbin/new"):
            self.make({"sbin/new": (0o555, b"")}, 0)


if __name__ == "__main__":
    unittest.main()
