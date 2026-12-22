#!/bin/sh
# Checks the UFS file server with the operations of ufs_ops.c, for UFS1 and
# UFS2, and with fsck_ffs after the unmount.
. ./lib.sh
disk 64

run newfs -O ${1:-2} /dev/vnd0
mnt
mount | grep "on $M type ufs" >/dev/null || FAIL "mount shows no ufs"
./ufs_ops $M || fail=1
unmount_check

# The data is there after a new mount, also for a mount that cannot write.
mnt -r
./ufs_ops -v $M || fail=1
( : > $M/new ) 2>/dev/null && FAIL "a write on a read-only mount"
unmount_check
exit $fail
