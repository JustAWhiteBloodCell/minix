#!/bin/sh
# Checks a mounted ZFS dataset: the operations of ufs_ops.c, parallel
# processes, snapshots, the ".zfs" directory, and the data after an unmount,
# and after an export and an import.
. ./lib.sh
disks 256
M=/$P

run zpool create -f $P /dev/vnd0 || exit 1
mount | grep "^$P on $M type zfs" >/dev/null || FAIL "mount shows no zfs"

# FreeBSD gives ".zfs/snapshot" the number 2. The first file of a dataset can
# have it also, thus the file could not be opened.
echo first >$M/first
[ "$(cat $M/first)" = first ] || FAIL "the first file has wrong data"
[ -d $M/.zfs/snapshot ] || FAIL "no directory .zfs/snapshot"
set -- $(ls -di $M/.zfs/snapshot) && snapshot=$1
set -- $(ls -i $M/first)
[ "$1" != "$snapshot" ] || FAIL "a file has the number of .zfs/snapshot"

./ufs_ops $M || fail=1
./ufs_stress $M 8 20 || fail=1

# A file of many records. The skip of the data that zfs_write() has already
# copied (UIO_NOCOPY) copied to the address 0, and the service failed.
dd if=/dev/urandom of=$M/big bs=1m count=20 2>/dev/null || FAIL "dd"
sum=$(md5 -q $M/big)
echo old >$M/file
run zfs snapshot $P@snap
echo new >$M/file
rm $M/first
run zfs rollback $P@snap
[ "$(cat $M/file)" = old ] || FAIL "the rollback did not bring the old data"
[ -f $M/first ] || FAIL "the rollback did not bring the file"

# umount(8) must not stop the service: it also has /dev/zfs and the pool.
run umount $M
[ ! -e $M/big ] || FAIL "the dataset is still mounted"
run zfs mount $P
[ "$(md5 -q $M/big)" = "$sum" ] || FAIL "wrong data after a mount"
run zpool export $P
run zpool import -d /dev $P
[ "$(md5 -q $M/big)" = "$sum" ] || FAIL "wrong data after an import"
./ufs_ops -v $M || fail=1
scrub_check
exit $fail
