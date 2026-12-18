#!/bin/sh
# Changes through a writable MAP_SHARED mapping reach the disk. The script
# makes an MFS file system on the RAM disk, writes through a mapping
# ("mmap_shared write"), and unmounts the file system. Then it mounts it
# again and reads the file from the disk ("mmap_shared verify").
# Arguments: the directory of the compiled mmap_shared program.

prog=$1/mmap_shared
fail=0

umount /dev/ram >/dev/null 2>&1 || true
ramdisk 4096 /dev/ram >/dev/null 2>&1
mkfs.mfs /dev/ram >/dev/null 2>&1 || { echo "FAIL: mkfs.mfs"; exit 1; }
mount /dev/ram /mnt >/dev/null 2>&1 || { echo "FAIL: mount"; exit 1; }
$prog /mnt || fail=1
$prog write /mnt/wb || fail=1
umount /dev/ram >/dev/null 2>&1 || { echo "FAIL: umount"; fail=1; }
mount /dev/ram /mnt >/dev/null 2>&1 || { echo "FAIL: mount again"; exit 1; }
$prog verify /mnt/wb || fail=1
umount /dev/ram >/dev/null 2>&1
exit $fail
