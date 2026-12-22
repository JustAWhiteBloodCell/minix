#!/bin/sh
# Checks that a mirror and a RAID-Z give the correct data after one disk got
# random data, and that a scrub repairs the disk. Then one disk is offline
# during writes, and gets the data when it is back.
. ./lib.sh

for pool in "mirror /dev/vnd0 /dev/vnd1" \
    "raidz /dev/vnd0 /dev/vnd1 /dev/vnd2 /dev/vnd3"
do
	disks 128
	run zpool create -f $P $pool || exit 1
	dd if=/dev/urandom of=/$P/big bs=1m count=40 2>/dev/null || FAIL "dd"
	sum=$(md5 -q /$P/big)
	run zpool export $P

	# The labels of the pool are in the first and the last MB of the disk.
	dd if=/dev/urandom of=/dev/vnd1 bs=1m seek=8 count=100 conv=notrunc \
	    2>/dev/null || FAIL "dd to the disk"
	run zpool import -d /dev $P || exit 1
	[ "$(md5 -q /$P/big)" = "$sum" ] ||
	    FAIL "$pool: wrong data with a damaged disk"
	scrub_check
	zpool status $P | grep "repaired 0B" >/dev/null &&
	    FAIL "$pool: the scrub repaired nothing"
	run zpool clear $P
	scrub_check
	zpool status $P | grep "repaired 0B" >/dev/null ||
	    FAIL "$pool: the first scrub did not repair all"

	run zpool offline $P vnd1
	dd if=/dev/urandom of=/$P/new bs=1m count=10 2>/dev/null || FAIL "dd"
	sum=$(md5 -q /$P/new)
	run zpool online $P vnd1
	run zpool wait -t resilver $P
	run zpool offline $P vnd0
	[ "$(md5 -q /$P/new)" = "$sum" ] ||
	    FAIL "$pool: the disk did not get the data"
	run zpool online $P vnd0
	run zpool wait -t resilver $P
	scrub_check
	run zpool destroy $P
done
exit $fail
