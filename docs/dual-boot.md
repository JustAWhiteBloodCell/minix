# Dual boot

This document is the design for the installation of MINIX-CS on a disk that
has a different system. `minix-install` erases the full disk. The new mode
keeps the partitions that are on the disk, and puts MINIX-CS in the free
space.

## Where we are

* The disk drivers read only MBR partition tables (`drvlib.c` of
  libblockdriver): four primary partitions (`p0` to `p3`, the devfs names
  `s1` to `s4`), the four MINIX sub-partitions of each (`s1a` to `s1d`), and
  the logical partitions of an extended partition.
* Step 1 is done: the drivers read a GPT (`gpt_partition()` in `drvlib.c`),
  and devfs and `lsblk` show its partitions as `ada0p1` and up. Check:
  `_gpt_disk()` of the `ufs` suite.
* Computers with Windows or a new Linux system have a GPT with UEFI. A disk
  with Windows has four partitions or more: the EFI system partition (ESP),
  the MSR, Windows, and the recovery partition.
* MINIX-CS cannot change the boot entries of UEFI (no EFI variables).

## Steps

| Step | Work | Test |
|---|---|---|
| 1 | The drivers read a GPT: the partitions 1 to 20 of the GPT become devices. devfs names them `ada0p1` to `ada0p20` | QEMU disk with a GPT that `sfdisk` makes on the host, with 6 partitions and a hole: `lsblk` shows each partition with its size; a file system on partition 6 mounts |
| 2 | `partition(8)` adds partitions to a GPT in free space (it writes the two copies of the table and their CRCs) | The host (`sfdisk --verify`, `sgdisk -v`) accepts the table |
| 3 | `minix-install -k` (keep): it shows the free space, and makes `/boot`, `/` and `/home` there. GRUB for UEFI goes to the ESP of the disk; GRUB for a BIOS goes to the MBR only on a disk with an MBR | Install suite: a disk with a GPT, an ESP with a file of the "other system", and an ext4 partition. After the installation the other partitions are not changed (checksums), and MINIX-CS starts with UEFI |
| 4 | The GRUB menu has an entry for the other system: `chainloader` of the file of the other boot loader on the ESP (for example `EFI/Microsoft/Boot/bootmgfw.efi`) | The menu has the entry; the entry starts the file (a small EFI program in the test) |

## Decisions

* **Names.** A disk with a GPT uses FreeBSD names: `ada0p1` and up. The
  MINIX names (`c0d0p0`) of the first four stay the same. The partitions 5 to
  20 use the device numbers of the sub-partitions, which a GPT does not have.
  A disk with an MBR keeps its names.
* **The ESP.** The installer does not make a second ESP: some firmware uses
  only the first. It puts GRUB in `EFI/MINIX-CS/grubx64.efi`. If the ESP has
  no `EFI/BOOT/BOOTX64.EFI`, the installer also puts GRUB there, thus the
  firmware starts it without a boot entry. Otherwise the installer tells how
  to add a boot entry (in the firmware setup, or with `efibootmgr` or
  `bcdedit` of the other system), and the GRUB of the other system can
  start MINIX-CS with `chainloader`.
* **MBR disks.** The keep mode also works on a disk with an MBR, if there are
  enough free primary partitions (2 for `/boot` and `/`, 3 with `/home`).
  Otherwise the installer stops and tells why.
* **Safety.** The keep mode never writes outside the free space, the
  partition table and the files `EFI/MINIX-CS` and `EFI/BOOT/BOOTX64.EFI` of
  the ESP. It shows the plan and asks before it writes.

## Open

* The order of the GPT partitions: the drivers keep the order of the table,
  not the order on the disk. A new partition can come before an old one in
  the table; the names of the old ones stay the same.
* Disks with more than 20 GPT partitions: the partitions after 20 have no
  device.
