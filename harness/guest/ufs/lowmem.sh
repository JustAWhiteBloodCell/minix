#!/bin/sh
# Checks that the UFS service lives when user processes use all memory (see
# ufs_lowmem.c), and that the file system is clean after that.
. ./lib.sh
disk 256
run newfs /dev/vnd0 || exit 1
mnt
./ufs_lowmem $M || fail=1
grep -q " $M " /etc/mtab 2>/dev/null || mount | grep -q " on $M " ||
    FAIL "the file system is not mounted after the check"
unmount_check
exit $fail
