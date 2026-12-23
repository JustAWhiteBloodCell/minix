"""Tests of the build commands of the harness (no container starts)."""

import hashlib
import os
import struct
import tarfile
import tempfile
import types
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


class DropX11Test(unittest.TestCase):
    """A build with X11 and then one without it use the same system root. The
    files of X11 in it stopped the second build ("extra files in DESTDIR")."""

    def _root(self, d: str, *files: str) -> Path:
        for name in ("bin/sh", *files):
            path = Path(d) / "destdir.amd64" / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("")
        return Path(d) / "destdir.amd64"

    def test_removes_a_system_root_with_x11(self):
        with tempfile.TemporaryDirectory() as d:
            root = self._root(d, "usr/X11R7/lib/libX11.so", "etc/X11/xinit/xinitrc")
            build.drop_x11(Path(d), "amd64")
            self.assertFalse(root.exists())

    def test_keeps_a_system_root_without_x11(self):
        with tempfile.TemporaryDirectory() as d:
            root = self._root(d)
            build.drop_x11(Path(d), "amd64")
            self.assertTrue((root / "bin/sh").exists())

    def test_first_build(self):
        with tempfile.TemporaryDirectory() as d:
            build.drop_x11(Path(d), "amd64")


class Qcow2BootTest(unittest.TestCase):
    """The writable disk image gets GRUB without grub-bios-setup: boot.img in
    the MBR must keep the partition table, and the blocklist of the core
    image must give all its sectors after the first."""

    def _disk(self, d: Path) -> Path:
        disk = d / "disk.img"
        with open(disk, "wb") as f:
            f.truncate(4 << 20)
            f.seek(510)
            f.write(b"\x55\xaa")
        build.set_mbr_entry(disk, 0, 0x81, 2048, 4096)
        build.set_mbr_entry(disk, 3, 0x83, 6144, 2048)
        return disk

    def test_mbr_entries(self):
        with tempfile.TemporaryDirectory() as d:
            disk = self._disk(Path(d))
            self.assertEqual(build.mbr_entries(disk),
                             [(0x81, 2048, 4096), (0, 0, 0), (0, 0, 0), (0x83, 6144, 2048)])

    def test_install_keeps_the_table_and_sets_the_blocklist(self):
        with tempfile.TemporaryDirectory() as d:
            disk = self._disk(Path(d))
            before = disk.read_bytes()[440:512]
            boot = bytes([0xeb]) + bytes(511)
            core = bytearray(b"\xcc" * (512 * 10 + 100))
            core[512 - 2:512] = (0x820).to_bytes(2, "little")
            build.install_grub_mbr(disk, boot, bytes(core))
            data = disk.read_bytes()
            self.assertEqual(data[0], 0xeb)
            self.assertEqual(data[440:512], before)
            start = int.from_bytes(data[512 + 500:512 + 508], "little")
            count = int.from_bytes(data[512 + 508:512 + 510], "little")
            self.assertEqual((start, count), (2, 10))
            self.assertEqual(data[512 * 2:512 * 3], b"\xcc" * 512)

    def test_core_image_must_fit_before_the_first_partition(self):
        with tempfile.TemporaryDirectory() as d:
            disk = self._disk(Path(d))
            with self.assertRaises(build.HarnessError):
                build.install_grub_mbr(disk, bytes(512), bytes(512 * 2048))


class InstallerGrubTest(unittest.TestCase):
    """minix-install writes core.img with dd: the file must be full sectors,
    and its blocklist must be complete, because no program changes it."""

    def test_core_image_is_padded_and_has_its_blocklist(self):
        core = bytearray(512 * 3 + 7)
        struct.pack_into("<H", core, build.DISKBOOT_BLOCKLIST + 10, 0x820)
        out = build.grub_core(bytes(core))
        self.assertEqual(len(out), 4 * 512)
        self.assertEqual(struct.unpack_from("<QHH", out, build.DISKBOOT_BLOCKLIST),
                         (2, 3, 0x820))


class InstallSetsTest(unittest.TestCase):
    """minix-install reads the names, sizes and checksums of the sets in INDEX."""

    def test_index_has_the_sets_that_an_image_does_not_have(self):
        with tempfile.TemporaryDirectory() as d:
            cfg = types.SimpleNamespace(state=Path(d))
            source = Path(d) / "obj.amd64-smp" / "releasedir" / "amd64" / "binary" / "sets"
            source.mkdir(parents=True)
            data = Path(d) / "file"
            data.write_bytes(bytes(1500))
            for name in ("minix-base", "minix-comp", "tests"):
                with tarfile.open(source / f"{name}.tgz", "w:gz") as tar:
                    tar.add(data, "file")
            dest = Path(d) / "sets"
            build.install_sets(cfg, "amd64", True, dest)
            digest = hashlib.sha512((source / "minix-comp.tgz").read_bytes()).hexdigest()
            self.assertEqual((dest / "INDEX").read_text(), f"minix-comp 2 {digest}\n")
            self.assertEqual(sorted(p.name for p in dest.iterdir()),
                             ["INDEX", "minix-comp.tgz"])


if __name__ == "__main__":
    unittest.main()
