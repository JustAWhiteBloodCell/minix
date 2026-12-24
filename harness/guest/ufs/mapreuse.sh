#!/bin/sh
# The pages of a shared mapping of a removed file do not go to a new file
# with the same number (ufs_mapreuse.c); fsck_ffs then finds no error.
. ./lib.sh
disk 16

run newfs /dev/vnd0
mnt
./ufs_mapreuse $M || fail=1
unmount_check
exit $fail
