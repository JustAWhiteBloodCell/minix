"""Read MINIX file systems (MFS V3) from disk images, without root access.

The module reads raw and qcow2 images (with a chain of backing files), the
MBR partition table, and the MFS V3 on-disk format of minix/fs/mfs. It only
reads: it never writes to an image.

If a node runs, its disk can change during the read and the result can be
inconsistent. Stop the node for a consistent view.
"""

import stat
import struct
from dataclasses import dataclass
from pathlib import Path

from .config import HarnessError

SECTOR = 512


# --- Images -----------------------------------------------------------------

class Image:
    size: int

    def read(self, offset: int, length: int) -> bytes:
        raise NotImplementedError

    def close(self) -> None:
        pass


class RawImage(Image):
    def __init__(self, path: Path):
        self.file = open(path, "rb")
        self.size = self.file.seek(0, 2)

    def read(self, offset: int, length: int) -> bytes:
        self.file.seek(offset)
        data = self.file.read(length)
        return data + bytes(length - len(data))

    def close(self) -> None:
        self.file.close()


class Qcow2Image(Image):
    """A qcow2 reader for the images that qemu-img makes without options."""

    _INCOMPAT_CORRUPT = 1 << 1
    _INCOMPAT_DATA_FILE = 1 << 2
    _INCOMPAT_EXTL2 = 1 << 4
    _L2_COMPRESSED = 1 << 62
    _L2_ZERO = 1
    _OFFSET_MASK = 0x00FFFFFFFFFFFE00

    def __init__(self, path: Path):
        self.file = open(path, "rb")
        header = self.file.read(112)
        (magic, version, backing_offset, backing_size, self.cluster_bits, self.size,
         crypt, l1_size, l1_offset) = struct.unpack(">4sIQIIQIIQ", header[:48])
        if magic != b"QFI\xfb":
            raise HarnessError(f"{path} is not a qcow2 image")
        incompat = struct.unpack(">Q", header[72:80])[0] if version >= 3 else 0
        if crypt or incompat & (self._INCOMPAT_CORRUPT | self._INCOMPAT_DATA_FILE |
                                self._INCOMPAT_EXTL2):
            raise HarnessError(f"{path}: this qcow2 feature is not supported")
        self.cluster_size = 1 << self.cluster_bits
        self.l2_entries = self.cluster_size // 8
        self.file.seek(l1_offset)
        self.l1 = struct.unpack(f">{l1_size}Q", self.file.read(8 * l1_size))
        self.l2_cache: dict[int, tuple] = {}
        self.backing: Image | None = None
        if backing_offset:
            self.file.seek(backing_offset)
            name = self.file.read(backing_size).decode()
            self.backing = open_image((path.parent / name).resolve())

    def _cluster(self, index: int) -> tuple[int, bool]:
        """Return (host offset, is zero) of a guest cluster. Offset 0: not allocated."""
        l1_index, l2_index = divmod(index, self.l2_entries)
        if l1_index >= len(self.l1):
            return 0, False
        l2_offset = self.l1[l1_index] & self._OFFSET_MASK
        if not l2_offset:
            return 0, False
        table = self.l2_cache.get(l2_offset)
        if table is None:
            self.file.seek(l2_offset)
            table = struct.unpack(f">{self.l2_entries}Q", self.file.read(self.cluster_size))
            self.l2_cache[l2_offset] = table
        entry = table[l2_index]
        if entry & self._L2_COMPRESSED:
            raise HarnessError("compressed qcow2 clusters are not supported")
        return entry & self._OFFSET_MASK, bool(entry & self._L2_ZERO)

    def read(self, offset: int, length: int) -> bytes:
        out = bytearray()
        while length > 0:
            index, within = divmod(offset, self.cluster_size)
            count = min(length, self.cluster_size - within)
            host, zero = self._cluster(index)
            if zero:
                out += bytes(count)
            elif host:
                self.file.seek(host + within)
                out += self.file.read(count)
            elif self.backing and offset < self.backing.size:
                out += self.backing.read(offset, count)
            else:
                out += bytes(count)
            offset += count
            length -= count
        return bytes(out)

    def close(self) -> None:
        self.file.close()
        if self.backing:
            self.backing.close()


def open_image(path: Path) -> Image:
    with open(path, "rb") as probe:
        magic = probe.read(4)
    return Qcow2Image(path) if magic == b"QFI\xfb" else RawImage(path)


# --- Partitions -------------------------------------------------------------

# The partitions of the MINIX hard disk image, in the order of
# releasetools/x86_hdimage.sh: c0d0p0, c0d0p1 and c0d0p2.
PARTITION_NAMES = {"root": 0, "usr": 1, "home": 2}


@dataclass
class Partition:
    number: int
    type: int
    offset: int
    size: int


def partitions(image: Image) -> list[Partition]:
    mbr = image.read(0, SECTOR)
    if mbr[510:512] != b"\x55\xaa":
        raise HarnessError("the image has no MBR partition table")
    result = []
    for number in range(4):
        entry = mbr[446 + 16 * number: 446 + 16 * (number + 1)]
        ptype = entry[4]
        start, count = struct.unpack("<II", entry[8:16])
        if ptype and count:
            result.append(Partition(number, ptype, start * SECTOR, count * SECTOR))
    return result


def find_partition(image: Image, which: str) -> Partition:
    number = PARTITION_NAMES.get(which)
    if number is None:
        if not which.isdigit():
            raise HarnessError(f"unknown partition '{which}': use root, usr, home or 0-3")
        number = int(which)
    for part in partitions(image):
        if part.number == number:
            return part
    raise HarnessError(f"the image has no partition {which}")


# --- MFS V3 -------------------------------------------------------------------

SUPER_V3 = 0x4D5A
ROOT_INODE = 1
INODE_SIZE = 64
DIRENT_SIZE = 64
NAME_MAX = 60
NR_DZONES = 7

_SUPER = struct.Struct("<IHhhHhHiIhhHB")
_INODE = struct.Struct("<HHhHiiii10I")
_DIRENT = struct.Struct("<I60s")


@dataclass
class Inode:
    number: int
    mode: int
    nlinks: int
    uid: int
    gid: int
    size: int
    atime: int
    mtime: int
    ctime: int
    zones: tuple

    @property
    def is_dir(self) -> bool:
        return stat.S_ISDIR(self.mode)

    @property
    def rdev(self) -> int:
        """Return the device number of a device file (kept in the first zone field)."""
        if stat.S_ISCHR(self.mode) or stat.S_ISBLK(self.mode):
            return self.zones[0]
        return 0


class MinixFS:
    root = ROOT_INODE

    def __init__(self, image: Image, offset: int = 0):
        self.image = image
        self.offset = offset
        sb = _SUPER.unpack(image.read(offset + 1024, _SUPER.size))
        (self.ninodes, _, imap_blocks, zmap_blocks, self.first_data_zone, self.log_zone_size, _, _,
         self.zones, magic, _, self.block_size, _) = sb
        if magic != SUPER_V3:
            raise HarnessError(f"no MFS V3 file system at offset {offset} "
                               f"(magic 0x{magic & 0xffff:04x})")
        self.imap_blocks = imap_blocks
        self.zmap_blocks = zmap_blocks
        self.inode_table = 2 + imap_blocks + zmap_blocks
        self.indirects = self.block_size // 4
        self._inodes: dict[int, Inode] = {}

    def read_block(self, block: int) -> bytes:
        return self.image.read(self.offset + block * self.block_size, self.block_size)

    def inode(self, number: int) -> Inode:
        cached = self._inodes.get(number)
        if cached:
            return cached
        if not 1 <= number <= self.ninodes:
            raise HarnessError(f"inode {number} is out of range")
        pos = self.offset + self.inode_table * self.block_size + (number - 1) * INODE_SIZE
        fields = _INODE.unpack(self.image.read(pos, INODE_SIZE))
        inode = Inode(number, *fields[:8], zones=fields[8:])
        self._inodes[number] = inode
        return inode

    def _indirect(self, zone: int, index: int) -> int:
        if not zone:
            return 0
        block = self.read_block(zone << self.log_zone_size)
        return struct.unpack_from("<I", block, index * 4)[0]

    def _map(self, inode: Inode, file_block: int) -> int:
        """Return the disk block of a file block. 0 means a hole."""
        zone_index, within = divmod(file_block, 1 << self.log_zone_size)
        if zone_index < NR_DZONES:
            zone = inode.zones[zone_index]
        else:
            zone_index -= NR_DZONES
            if zone_index < self.indirects:
                zone = self._indirect(inode.zones[NR_DZONES], zone_index)
            else:
                zone_index -= self.indirects
                outer, inner = divmod(zone_index, self.indirects)
                if outer >= self.indirects:
                    raise HarnessError("file is too large for MFS")
                zone = self._indirect(self._indirect(inode.zones[NR_DZONES + 1], outer), inner)
        return (zone << self.log_zone_size) + within if zone else 0

    def read(self, inode: Inode, offset: int, length: int) -> bytes:
        end = min(inode.size, offset + length)
        out = bytearray()
        while offset < end:
            file_block, within = divmod(offset, self.block_size)
            count = min(end - offset, self.block_size - within)
            block = self._map(inode, file_block)
            out += self.read_block(block)[within:within + count] if block else bytes(count)
            offset += count
        return bytes(out)

    def readdir(self, inode: Inode) -> list[tuple[str, int]]:
        if not inode.is_dir:
            raise NotADirectoryError(inode.number)
        data = self.read(inode, 0, inode.size)
        entries = []
        for pos in range(0, len(data) - DIRENT_SIZE + 1, DIRENT_SIZE):
            number, raw = _DIRENT.unpack_from(data, pos)
            if number:
                entries.append((raw.split(b"\0", 1)[0].decode(errors="surrogateescape"), number))
        return entries

    def lookup(self, directory: Inode, name: str) -> Inode | None:
        for entry, number in self.readdir(directory):
            if entry == name:
                return self.inode(number)
        return None

    def readlink(self, inode: Inode) -> str:
        return self.read(inode, 0, inode.size).decode(errors="surrogateescape")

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
        """Return (blocks, free blocks, inodes, free inodes, block size)."""
        free_zones, free_inodes = self.free_counts()
        return (self.zones << self.log_zone_size, free_zones << self.log_zone_size,
                self.ninodes, free_inodes, self.block_size)

    def free_counts(self) -> tuple[int, int]:
        """Return (free zones, free inodes), counted from the bitmaps."""
        def zeros(first_block: int, blocks: int, bits: int) -> int:
            data = b"".join(self.read_block(first_block + i) for i in range(blocks))
            used = sum(bin(byte).count("1") for byte in data[:(bits + 7) // 8])
            return max(bits - used, 0)
        free_inodes = zeros(2, self.imap_blocks, self.ninodes + 1)
        # Bit 0 of each map is reserved and always set.
        free_zones = zeros(2 + self.imap_blocks, self.zmap_blocks,
                           self.zones - self.first_data_zone + 1)
        return free_zones, free_inodes
