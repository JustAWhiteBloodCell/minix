"""Read UFS file systems (UFS1 and UFS2 of FreeBSD) from disk images.

The module reads the on-disk format of sys/external/freebsd/sys/ufs: the
superblock, the inodes, the block map and the directories. It only reads: it
never writes to an image. The class UfsFS has the interface of
mfs.MinixFS, thus the commands 'mxh fs' and 'mxh mount' use both.

If a node runs, its disk can change during the read and the result can be
inconsistent. Stop the node for a consistent view.
"""

import stat
import struct
from dataclasses import dataclass

from .config import HarnessError
from .mfs import Image, Inode

# The places where newfs puts the superblock (SBLOCKSEARCH in ffs/fs.h).
SUPERBLOCK_OFFSETS = (65536, 8192, 0, 262144)
SUPERBLOCK_SIZE = 1376
UFS1_MAGIC = 0x011954
UFS2_MAGIC = 0x19540119
ROOT_INODE = 2
NDADDR = 12
NIADDR = 3
DIRBLKSIZ = 512

# Byte offsets of the fields of struct fs (ffs/fs.h) that the reader uses.
_FS_IBLKNO = 16
_FS_OLD_CGOFFSET = 24
_FS_OLD_CGMASK = 28
_FS_OLD_DSIZE = 40
_FS_NCG = 44
_FS_BSIZE = 48
_FS_FSIZE = 52
_FS_FRAG = 56
_FS_IPG = 184
_FS_FPG = 188
_FS_OLD_CSTOTAL = 192   # struct csum: 4 x int32
_FS_CSTOTAL = 1008      # struct csum_total: int64
_FS_DSIZE = 1088
_FS_MAXSYMLINKLEN = 1320
_FS_MAGIC = 1372

# The fields of the inodes (ufs/dinode.h) up to the block pointers.
_DINODE1 = struct.Struct("<Hh4xQiiiiii12i3i4xIIII")
_DINODE2 = struct.Struct("<HhIIIQQqqqqiiiiIIIIQQ12q3q")
_DIRECT = struct.Struct("<IHBB")


@dataclass
class UfsInode(Inode):
    # The bytes of the block pointers: a short symbolic link keeps its
    # target there.
    short: bytes = b""

    @property
    def rdev(self) -> int:
        """Return the device number of a device file (in the first block
        pointer, 32 bits)."""
        if stat.S_ISCHR(self.mode) or stat.S_ISBLK(self.mode):
            return self.zones[0] & 0xFFFFFFFF
        return 0


def _i32(data: bytes, offset: int) -> int:
    return struct.unpack_from("<i", data, offset)[0]


def _i64(data: bytes, offset: int) -> int:
    return struct.unpack_from("<q", data, offset)[0]


def probe(image: Image, offset: int) -> bool:
    """Return True if a UFS file system starts at offset."""
    return any(_i32(image.read(offset + sb + _FS_MAGIC, 4), 0) in (UFS1_MAGIC, UFS2_MAGIC)
               for sb in SUPERBLOCK_OFFSETS)


class UfsFS:
    root = ROOT_INODE

    def __init__(self, image: Image, offset: int = 0):
        self.image = image
        self.offset = offset
        for sb_offset in SUPERBLOCK_OFFSETS:
            sb = image.read(offset + sb_offset, SUPERBLOCK_SIZE)
            magic = _i32(sb, _FS_MAGIC)
            if magic in (UFS1_MAGIC, UFS2_MAGIC):
                break
        else:
            raise HarnessError(f"no UFS file system at offset {offset}")
        self.ufs2 = magic == UFS2_MAGIC
        self.iblkno = _i32(sb, _FS_IBLKNO)
        self.old_cgoffset = _i32(sb, _FS_OLD_CGOFFSET)
        self.old_cgmask = _i32(sb, _FS_OLD_CGMASK)
        self.ncg = _i32(sb, _FS_NCG)
        self.block_size = _i32(sb, _FS_BSIZE)
        self.frag_size = _i32(sb, _FS_FSIZE)
        self.frag = _i32(sb, _FS_FRAG)
        self.ipg = _i32(sb, _FS_IPG)
        self.fpg = _i32(sb, _FS_FPG)
        self.maxsymlinklen = _i32(sb, _FS_MAXSYMLINKLEN)
        if self.ufs2:
            self.inode_size, self.pointer_size = 256, 8
            self.data_frags = _i64(sb, _FS_DSIZE)
            _, nbfree, nifree, nffree = struct.unpack_from("<4q", sb, _FS_CSTOTAL)
        else:
            self.inode_size, self.pointer_size = 128, 4
            self.data_frags = _i32(sb, _FS_OLD_DSIZE)
            _, nbfree, nifree, nffree = struct.unpack_from("<4i", sb, _FS_OLD_CSTOTAL)
        self.free_frags = nbfree * self.frag + nffree
        self.free_inodes = nifree
        self.ninodes = self.ncg * self.ipg
        self.indirects = self.block_size // self.pointer_size
        self._inodes: dict[int, UfsInode] = {}

    def _cgstart(self, cg: int) -> int:
        """The first fragment of a cylinder group (cgstart in ffs/fs.h)."""
        start = self.fpg * cg
        if not self.ufs2:
            start += self.old_cgoffset * (cg & ~self.old_cgmask)
        return start

    def _read_frags(self, frag: int, length: int) -> bytes:
        return self.image.read(self.offset + frag * self.frag_size, length)

    def inode(self, number: int) -> UfsInode:
        cached = self._inodes.get(number)
        if cached:
            return cached
        if not ROOT_INODE <= number < self.ninodes:
            raise HarnessError(f"inode {number} is out of range")
        cg, index = divmod(number, self.ipg)
        pos = (self._cgstart(cg) + self.iblkno) * self.frag_size + index * self.inode_size
        raw = self.image.read(self.offset + pos, self.inode_size)
        if self.ufs2:
            f = _DINODE2.unpack_from(raw)
            mode, nlinks, uid, gid, size = f[0], f[1], f[2], f[3], f[5]
            atime, mtime, ctime = f[7], f[8], f[9]
            pointers = f[21:]
            short = raw[112:232]
        else:
            f = _DINODE1.unpack_from(raw)
            mode, nlinks, size = f[0], f[1], f[2]
            atime, mtime, ctime = f[3], f[5], f[7]
            pointers = f[9:24]
            uid, gid = f[26], f[27]
            short = raw[40:100]
        inode = UfsInode(number, mode, nlinks, uid, gid, size, atime, mtime, ctime,
                         zones=pointers, short=short)
        self._inodes[number] = inode
        return inode

    def _pointer(self, block: int, index: int) -> int:
        if not block:
            return 0
        data = self._read_frags(block, self.block_size)
        fmt = "<q" if self.ufs2 else "<i"
        return struct.unpack_from(fmt, data, index * self.pointer_size)[0]

    def _map(self, inode: Inode, file_block: int) -> int:
        """Return the first fragment of a file block. 0 means a hole."""
        if file_block < NDADDR:
            return inode.zones[file_block]
        file_block -= NDADDR
        span = 1
        for level in range(NIADDR):
            span *= self.indirects
            if file_block < span:
                block = inode.zones[NDADDR + level]
                for _ in range(level + 1):
                    span //= self.indirects
                    index, file_block = divmod(file_block, span)
                    block = self._pointer(block, index)
                return block
            file_block -= span
        raise HarnessError("file is too large for UFS")

    def read(self, inode: Inode, offset: int, length: int) -> bytes:
        end = min(inode.size, offset + length)
        out = bytearray()
        while offset < end:
            file_block, within = divmod(offset, self.block_size)
            count = min(end - offset, self.block_size - within)
            frag = self._map(inode, file_block)
            out += self._read_frags(frag, within + count)[within:] if frag else bytes(count)
            offset += count
        return bytes(out)

    def readdir(self, inode: Inode) -> list[tuple[str, int]]:
        if not inode.is_dir:
            raise NotADirectoryError(inode.number)
        data = self.read(inode, 0, inode.size)
        entries = []
        for chunk in range(0, len(data), DIRBLKSIZ):
            pos, end = chunk, min(chunk + DIRBLKSIZ, len(data))
            while pos + _DIRECT.size <= end:
                number, reclen, _, namlen = _DIRECT.unpack_from(data, pos)
                if reclen < _DIRECT.size:
                    break
                if number:
                    raw = data[pos + _DIRECT.size: pos + _DIRECT.size + namlen]
                    entries.append((raw.decode(errors="surrogateescape"), number))
                pos += reclen
        return entries

    def lookup(self, directory: Inode, name: str) -> Inode | None:
        for entry, number in self.readdir(directory):
            if entry == name:
                return self.inode(number)
        return None

    def readlink(self, inode: UfsInode) -> str:
        # A short target is in the inode, in the place of the block pointers.
        if inode.size < self.maxsymlinklen:
            raw = inode.short[:inode.size]
        else:
            raw = self.read(inode, 0, inode.size)
        return raw.decode(errors="surrogateescape")

    def resolve(self, path: str) -> Inode:
        """Return the inode of an absolute path. Follow symbolic links."""
        inode = self.inode(ROOT_INODE)
        parts = [p for p in path.split("/") if p]
        hops = 0
        while parts:
            name = parts.pop(0)
            child = self.lookup(inode, name)
            if child is None:
                raise FileNotFoundError(path)
            if stat.S_ISLNK(child.mode):
                hops += 1
                if hops > 16:
                    raise HarnessError(f"too many symbolic links in {path}")
                target = self.readlink(child)
                if target.startswith("/"):
                    inode = self.inode(ROOT_INODE)
                parts = [p for p in target.split("/") if p] + parts
                continue
            inode = child
        return inode

    def statfs(self) -> tuple[int, int, int, int, int]:
        """Return (blocks, free blocks, inodes, free inodes, block size), in
        fragments: the unit of the allocation."""
        return (self.data_frags, self.free_frags, self.ninodes, self.free_inodes,
                self.frag_size)
