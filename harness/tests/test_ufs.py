"""Test the UFS reader with images that the MINIX host tool nbmakefs makes."""

import os
import shutil
import struct
import subprocess
import tempfile
import threading
import unittest
from pathlib import Path

from mxh import config, fuse, mfs, ufs


def _find_makefs() -> str | None:
    """The newest nbmakefs of the object directories (i386, amd64, SMP)."""
    cfg = config.load()
    found = list(cfg.state.glob("obj.*/tooldir*/bin/nbmakefs"))
    return str(max(found, key=lambda p: p.stat().st_mtime)) if found else None


MAKEFS = _find_makefs()
PART_OFFSET = 2048 * 512
# A target that does not fit in the inode, and one that fits.
LONG_TARGET = "sub/" + "x" * 150 + "/../large"


@unittest.skipUnless(MAKEFS, "nbmakefs is missing: run 'mxh build' first")
class UfsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        tmp = Path(cls.tmp.name)
        cls.small = bytes(range(256)) * 3
        # 9 MB: needs the double indirect blocks with 4 KB blocks.
        cls.large = os.urandom(9 * 2**20 + 123)
        tree = tmp / "tree"
        (tree / "sub" / ("x" * 150)).mkdir(parents=True)
        (tree / "small").write_bytes(cls.small)
        (tree / "sub" / "large").write_bytes(cls.large)
        (tree / "link").symlink_to("sub/large")
        (tree / "longlink").symlink_to(LONG_TARGET)
        os.link(tree / "small", tree / "hard")
        (tmp / "spec").write_text(
            "/set type=file uid=0 gid=0\n"
            ". type=dir mode=0755\n"
            "./small mode=0644 uid=2 gid=3\n"
            "./hard mode=0644 uid=2 gid=3\n"
            "./sub type=dir mode=0750\n"
            f"./sub/{'x' * 150} type=dir mode=0755\n"
            "./sub/large mode=0600\n"
            "./link type=link link=sub/large mode=0777\n"
            f"./longlink type=link link={LONG_TARGET} mode=0777\n"
            "./tty type=char device=native,4,1 mode=0600\n")
        cls.images = {}
        for version in (1, 2):
            fs_image = tmp / f"ufs{version}.fs"
            subprocess.run([MAKEFS, "-t", "ffs", "-o", f"version={version},bsize=4096,fsize=512",
                            "-F", str(tmp / "spec"), "-s", "32m",
                            str(fs_image), str(tree)], check=True, capture_output=True)
            raw = tmp / f"disk{version}.img"
            with open(raw, "wb") as disk:
                disk.seek(PART_OFFSET)
                disk.write(fs_image.read_bytes())
                size = disk.tell()
                # One FreeBSD partition (type 0xa5) at sector 2048.
                entry = struct.pack("<B3sB3sII", 0x80, b"", 0xa5, b"", 2048,
                                    (size - PART_OFFSET) // 512)
                disk.seek(446)
                disk.write(entry)
                disk.seek(510)
                disk.write(b"\x55\xaa")
            cls.images[version] = raw

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def open(self, path):
        image = mfs.open_image(path)
        self.addCleanup(image.close)
        part = mfs.find_partition(image, "root")
        self.assertTrue(ufs.probe(image, part.offset))
        return ufs.UfsFS(image, part.offset)

    def check_tree(self, fs):
        names = {name for name, _ in fs.readdir(fs.inode(fs.root))}
        self.assertEqual(names, {".", "..", "small", "hard", "sub", "link", "longlink", "tty"})
        small = fs.resolve("/small")
        self.assertEqual((small.uid, small.gid, small.mode & 0o777), (2, 3, 0o644))
        self.assertEqual(small.nlinks, 2)
        self.assertEqual(fs.resolve("/hard").number, small.number)
        self.assertEqual(fs.read(small, 0, small.size), self.small)
        large = fs.resolve("/sub/large")
        self.assertEqual(fs.read(large, 0, large.size), self.large)
        self.assertEqual(fs.read(large, 4000, 10000), self.large[4000:14000])
        self.assertEqual(fs.resolve("/link").number, large.number)
        self.assertEqual(fs.readlink(fs.lookup(fs.inode(fs.root), "longlink")), LONG_TARGET)
        self.assertEqual(fs.resolve("/longlink").number, large.number)
        tty = fs.resolve("/tty")
        self.assertEqual(os.major(tty.rdev), 4)
        self.assertEqual(os.minor(tty.rdev), 1)
        blocks, free, inodes, free_inodes, _ = fs.statfs()
        self.assertGreater(blocks, free)
        self.assertGreater(free, 0)
        self.assertGreater(inodes, free_inodes)
        self.assertGreater(free_inodes, 0)

    def test_ufs1(self):
        self.check_tree(self.open(self.images[1]))

    def test_ufs2(self):
        self.check_tree(self.open(self.images[2]))

    def test_all_inodes_written(self):
        """Every name of a large tree has an inode with a type.

        makefs initialized one block of inodes for each inode that it wrote.
        It writes the inodes out of the order of their numbers, thus a late
        initialization cleared inodes that it had written before.
        """
        tmp = Path(self.tmp.name)
        tree = tmp / "many"
        for d in range(60):
            sub = tree / f"d{d:02}"
            sub.mkdir(parents=True)
            for f in range(40):
                (sub / f"f{f:02}").write_text(f"{d} {f}\n")
        image = tmp / "many.fs"
        subprocess.run([MAKEFS, "-t", "ffs", "-o", "version=2,bsize=4096,fsize=512,density=4096",
                        "-s", "16m", str(image), str(tree)], check=True, capture_output=True)
        raw = mfs.open_image(image)
        self.addCleanup(raw.close)
        fs = ufs.UfsFS(raw, 0)
        empty = []
        for name, number in fs.readdir(fs.inode(fs.root)):
            if name.startswith("d"):
                for child, child_number in fs.readdir(fs.inode(number)):
                    if child not in (".", "..") and fs.inode(child_number).mode == 0:
                        empty.append(f"{name}/{child}")
        self.assertEqual(empty, [])
        self.assertEqual(fs.read(fs.resolve("/d59/f39"), 0, 10), b"59 39\n")

    def test_mfs_reader_refuses(self):
        image = mfs.open_image(self.images[2])
        self.addCleanup(image.close)
        with self.assertRaises(config.HarnessError):
            mfs.MinixFS(image, PART_OFFSET)

    @unittest.skipUnless(shutil.which("fusermount3") and os.path.exists("/dev/fuse"),
                         "FUSE is not available")
    def test_fuse_mount(self):
        mountpoint = Path(self.tmp.name, "mnt")
        mountpoint.mkdir(exist_ok=True)
        server = fuse.FuseServer(self.open(self.images[2]), str(mountpoint), "mxh-test")
        thread = threading.Thread(target=server.serve)
        thread.start()
        try:
            self.assertEqual(sorted(os.listdir(mountpoint)),
                             ["hard", "link", "longlink", "small", "sub", "tty"])
            self.assertEqual((mountpoint / "small").read_bytes(), self.small)
            self.assertEqual((mountpoint / "link").read_bytes(), self.large)
            self.assertEqual(os.readlink(mountpoint / "link"), "sub/large")
            self.assertGreater(os.statvfs(mountpoint).f_blocks, 0)
        finally:
            fuse.unmount(str(mountpoint))
            thread.join(10)
            server.close()


if __name__ == "__main__":
    unittest.main()
