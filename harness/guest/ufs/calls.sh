#!/bin/sh
# Many short calls to VFS and to the UFS file server on all CPUs (ufs_calls.c).
#
# Usage: calls.sh PROCS SECONDS
. ./lib.sh
disk 128
run newfs /dev/vnd0
mnt
./ufs_calls $M/file $1 $2 || fail=1
unmount_check
exit $fail
