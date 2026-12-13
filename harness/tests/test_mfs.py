"""Test the MFS, MBR and qcow2 readers with images that the MINIX host tools make."""

import os
import shutil
import struct
import subprocess
import tempfile
import threading
import unittest
from pathlib import Path

from mxh import config, fuse, mfs


def _find_mkfs() -> str | None:
    cfg = config.load()
    found = sorted(cfg.obj.glob("tooldir.*/bin/nbmkfs.mfs"))
    return str(found[0]) if found else None


MKFS = _find_mkfs()
PART_OFFSET = 2048 * 512


@unittest.skipUnless(MKFS, "nbmkfs.mfs is missing: run 'mxh build' first")
class MfsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        tmp = Path(cls.tmp.name)
        cls.small = bytes(range(256)) * 3
        cls.large = os.urandom(5 * 2**20 + 123)  # Needs double indirect zones.
        (tmp / "small").write_bytes(cls.small)
        (tmp / "large").write_bytes(cls.large)
        (tmp / "proto").write_text(
            "boot\n0 0\nd--755 0 0\n"
            f"  small ---644 2 3 {tmp}/small\n"
            "  sub d--750 0 0\n"
            f"    large ---600 0 0 {tmp}/large\n"
            "  $\n"
            "  link s--777 0 0 sub/large\n"
            "  tty c--600 0 0 4 1\n"
            "$\n")
        cls.raw = tmp / "disk.img"
        subprocess.run([MKFS, "-d", "-b", "4096", "-I", str(PART_OFFSET), str(cls.raw),
                        str(tmp / "proto")], check=True, capture_output=True)
        # One MINIX partition (type 0x81) at sector 2048.
        with open(cls.raw, "r+b") as disk:
            size = disk.seek(0, 2)
            entry = struct.pack("<B3sB3sII", 0x80, b"", 0x81, b"", 2048,
                                (size - PART_OFFSET) // 512)
            disk.seek(446)
            disk.write(entry)
            disk.seek(510)
            disk.write(b"\x55\xaa")

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def open(self, path):
        image = mfs.open_image(path)
        self.addCleanup(image.close)
        part = mfs.find_partition(image, "root")
        return mfs.MinixFS(image, part.offset)

    def check_tree(self, fs):
        names = {name for name, _ in fs.readdir(fs.inode(mfs.ROOT_INODE))}
        self.assertEqual(names, {".", "..", "small", "sub", "link", "tty"})
        small = fs.resolve("/small")
        self.assertEqual((small.uid, small.gid, small.mode & 0o777), (2, 3, 0o644))
        self.assertEqual(fs.read(small, 0, small.size), self.small)
        large = fs.resolve("/sub/large")
        self.assertEqual(fs.read(large, 0, large.size), self.large)
        self.assertEqual(fs.read(large, 4000, 10000), self.large[4000:14000])
        self.assertEqual(fs.resolve("/link").number, large.number)
        self.assertEqual(fs.resolve("/tty").rdev, (4 << 8) | 1)
        free_zones, free_inodes = fs.free_counts()
        self.assertGreaterEqual(free_zones, 0)
        self.assertGreater(free_inodes, 0)

    def test_raw_image(self):
        self.check_tree(self.open(self.raw))

    @unittest.skipUnless(shutil.which("qemu-img"), "qemu-img is missing")
    def test_qcow2_overlay(self):
        tmp = Path(self.tmp.name)
        base = tmp / "base.qcow2"
        overlay = tmp / "overlay.qcow2"
        subprocess.run(["qemu-img", "convert", "-O", "qcow2", str(self.raw), str(base)], check=True)
        subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "qcow2",
                        "-b", str(base), str(overlay)], check=True)
        self.check_tree(self.open(overlay))

    @unittest.skipUnless(shutil.which("fusermount3") and os.path.exists("/dev/fuse"),
                         "FUSE is not available")
    def test_fuse_mount(self):
        mountpoint = Path(self.tmp.name, "mnt")
        mountpoint.mkdir(exist_ok=True)
        server = fuse.FuseServer(self.open(self.raw), str(mountpoint), "mxh-test")
        thread = threading.Thread(target=server.serve)
        thread.start()
        try:
            self.assertEqual(sorted(os.listdir(mountpoint)), ["link", "small", "sub", "tty"])
            self.assertEqual((mountpoint / "small").read_bytes(), self.small)
            self.assertEqual((mountpoint / "link").read_bytes(), self.large)
            self.assertEqual(os.readlink(mountpoint / "link"), "sub/large")
            with self.assertRaises(OSError):
                (mountpoint / "new").write_text("x")
            self.assertGreater(os.statvfs(mountpoint).f_blocks, 0)
        finally:
            fuse.unmount(str(mountpoint))
            thread.join(10)
            server.close()

    def test_missing_file(self):
        with self.assertRaises(FileNotFoundError):
            self.open(self.raw).resolve("/nothing")


if __name__ == "__main__":
    unittest.main()
