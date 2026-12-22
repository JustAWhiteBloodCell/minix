"""An EFI system partition: a FAT32 file system with one file.

All data is at the start of the file system, thus a program can write the
partition as a short file: the rest of the partition has no data.
"""

import struct

SECTOR = 512
RESERVED = 32  # sectors before the first FAT
FATS = 2
MIN_CLUSTERS = 65525  # with fewer clusters, a file system is not FAT32
END = 0x0FFFFFFF  # the last cluster of a file
DATE = 0x0021  # 1980-01-01, the first date of FAT
DIRECTORY = 0x10
VOLUME_LABEL = 0x08


def _layout(sectors: int) -> tuple[int, int, int]:
    """Return the sectors of a cluster, the sectors of a FAT, and the number of
    clusters of a file system: the largest clusters that FAT32 permits."""
    best = None
    for cluster in (1, 2, 4, 8):
        # Each cluster has 4 bytes in each FAT; the first two entries are not
        # for clusters.
        fat = -(-((sectors - RESERVED) // cluster + 2) * 4 // SECTOR)
        clusters = (sectors - RESERVED - FATS * fat) // cluster
        if clusters >= MIN_CLUSTERS:
            best = cluster, fat, clusters
    if best is None:
        raise ValueError(f"{sectors} sectors are not sufficient for FAT32")
    return best


def _entry(name: str, attributes: int, cluster: int, size: int = 0) -> bytes:
    """A directory entry. name has the 11 characters of the format 8.3."""
    return struct.pack("<11sBBBHHHHHHHI", name.ljust(11).encode(), attributes, 0, 0, 0,
                       DATE, DATE, cluster >> 16, 0, DATE, cluster & 0xFFFF, size)


def image(size_mb: int, program: bytes) -> bytes:
    """Return the start of an EFI system partition of size_mb MiB, with the
    file EFI/BOOT/BOOTX64.EFI. The rest of the partition can have any data."""
    sectors = size_mb * 2048
    cluster, fat_sectors, clusters = _layout(sectors)
    cluster_bytes = cluster * SECTOR
    root, efi, boot, file = 2, 3, 4, 5
    length = -(-len(program) // cluster_bytes)
    used = file - 2 + length

    boot_sector = struct.pack(
        "<3s8sHBHBHHBHHHIIIHHIHH12sBBBI11s8s", b"\xeb\x58\x90", b"MINIX-CS", SECTOR, cluster,
        RESERVED, FATS, 0, 0, 0xF8, 0, 63, 255, 0, sectors, fat_sectors, 0, 0, root, 1, 6,
        b"", 0x80, 0, 0x29, 0x4D494E58, b"MINIX-CS".ljust(11), b"FAT32".ljust(8))
    boot_sector = boot_sector.ljust(SECTOR - 2, b"\0") + b"\x55\xaa"
    info = struct.pack("<I480sIII12sI", 0x41615252, b"", 0x61417272, clusters - used,
                       file + length, b"", 0xAA550000)
    start = (boot_sector + info).ljust(6 * SECTOR, b"\0") + boot_sector + info

    chain = [*range(file + 1, file + length), END]
    fat = struct.pack(f"<{5 + length}I", 0x0FFFFFF8, END, END, END, END, *chain)
    directories = [
        _entry("MINIX-CS", VOLUME_LABEL, 0) + _entry("EFI", DIRECTORY, efi),
        # ".." of a directory in the root directory is the cluster 0.
        _entry(".", DIRECTORY, efi) + _entry("..", DIRECTORY, 0) +
        _entry("BOOT", DIRECTORY, boot),
        _entry(".", DIRECTORY, boot) + _entry("..", DIRECTORY, efi) +
        _entry("BOOTX64 EFI", 0, file, len(program)),
    ]
    return b"".join([start.ljust(RESERVED * SECTOR, b"\0"),
                     fat.ljust(fat_sectors * SECTOR, b"\0") * FATS,
                     *(d.ljust(cluster_bytes, b"\0") for d in directories),
                     program.ljust(length * cluster_bytes, b"\0")])
