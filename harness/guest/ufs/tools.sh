#!/bin/sh
# Checks the programs of UFS: newfs, dumpfs, tunefs, fsck_ffs, growfs. They get
# the size of the disk with DIOCGMEDIASIZE and the size of a sector with
# DIOCGSECTORSIZE, which libblockdriver gives.
. ./lib.sh
disk 64

for v in 1 2; do
	run newfs -O $v -L vol$v /dev/vnd0
	check_clean "after newfs -O $v"
	dumpfs /dev/vnd0 >$D/dump || FAIL "dumpfs of UFS$v"
	grep "(UFS$v)" $D/dump >/dev/null || FAIL "newfs -O $v: no UFS$v"
	grep "vol$v" $D/dump >/dev/null || FAIL "newfs -L vol$v: no label"
done

run tunefs -m 3 -L data /dev/vnd0
dumpfs /dev/vnd0 >$D/dump
grep 'minfree.*3%' $D/dump >/dev/null || FAIL "tunefs -m 3"
grep 'data' $D/dump >/dev/null || FAIL "tunefs -L data"
check_clean "after tunefs"

# A file system of 16 MB grows to the size of the disk.
run newfs -s 32768 /dev/vnd0
before=`dumpfs /dev/vnd0 | awk '$1 == "ncg" { print $2; exit }'`
run growfs -y /dev/vnd0
after=`dumpfs /dev/vnd0 | awk '$1 == "ncg" { print $2; exit }'`
[ "$after" -gt "$before" ] || FAIL "growfs: $before groups, then $after"
check_clean "after growfs"

# fsck_ffs finds an error, repairs it, and then finds no error.
repair() {
	clean && FAIL "fsck_ffs does not find $1"
	fsck_ffs -y -f /dev/vnd0 >$D/out 2>&1
	check_clean "after the repair of $1"
}

# The first superblock (at 64 KB) is lost: there are copies.
run newfs /dev/vnd0
dd if=/dev/zero of=/dev/vnd0 bs=8192 seek=8 count=1 conv=notrunc 2>/dev/null
repair "a lost superblock"

# Inode 3 (the directory .snap) is lost, but its name is there.
run newfs /dev/vnd0
run clri /dev/vnd0 3
repair "a lost inode"
exit $fail
