#!/bin/sh
# 2000 files open at the same time on the root file system (UFS) and on an
# MFS file system on the RAM disk (see fs_open_many.c).
# Arguments: the directory of the compiled fs_open_many program.

prog=$1/fs_open_many
fail=0

$prog /tmp || fail=1

umount /dev/md0 >/dev/null 2>&1 || true
ramdisk 32768 /dev/md0 >/dev/null 2>&1
mkfs.mfs -i 4096 /dev/md0 >/dev/null 2>&1 || { echo "FAIL: mkfs.mfs"; exit 1; }
mount /dev/md0 /mnt >/dev/null 2>&1 || { echo "FAIL: mount"; exit 1; }
$prog /mnt || fail=1
umount /dev/md0 >/dev/null 2>&1 || { echo "FAIL: umount"; fail=1; }
exit $fail
