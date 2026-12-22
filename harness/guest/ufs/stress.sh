#!/bin/sh
# Checks the UFS file server with processes that work at the same time
# (ufs_stress.c), and with fsck_ffs after the unmount.
. ./lib.sh
disk 128
run newfs /dev/vnd0
mnt
./ufs_stress $M 8 8 || fail=1
[ -z "`ls $M | grep -v .snap`" ] || FAIL "files stay after ufs_stress"
unmount_check
exit $fail
