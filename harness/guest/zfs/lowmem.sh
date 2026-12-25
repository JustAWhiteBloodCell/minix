#!/bin/sh
# Checks that a program gets memory from the caches of the zfs and ufs
# services when VM has no other free memory.
#
# Issue: when the ARC of the zfs service had the free memory, a program that
# took memory fast got SIGSEGV. Root causes: a page fault of a user process
# failed at once when VM had no free page, and the ARC found out about low
# memory only when it polled (each second); the buffer cache of the ufs
# service did not give memory back. Fix: VM sends a notification to the
# services that ask for it (vm_lowmem_notify()), the services then run the
# vm_lowmem event (the ARC and the buffer cache shrink), and the page fault
# waits for free memory.
#
# The check fills the ARC with a file of half of the free memory (the disk
# of the pool is a file on UFS, thus the buffer cache of the ufs service
# fills also), then a program writes the free memory and the file cache of
# VM, less 1/8 of the limit of the ARC: this needs memory of the caches of
# the services. The program must not get SIGSEGV.
. ./lib.sh

mem_mb()
{
	awk '{ print int($2 * $1 / 1048576) }' /proc/meminfo
}

free_mb()
{
	awk '{ print int(($3 + $5) * $1 / 1048576) }' /proc/meminfo
}

zpool list >/dev/null	# starts the service
arc=$(($(mem_mb) / 8))
[ $arc -ge 64 ] || arc=64
file=$(($(free_mb) / 2))
disk=$((file * 2 + 64))
cleanup
trap cleanup 0
dd if=/dev/zero of=/usr/tmp/zfsdisk0 bs=1m count=1 seek=$((disk - 1)) \
    2>/dev/null || exit 1
run vndconfig vnd0 /usr/tmp/zfsdisk0 || exit 1
run zpool create -f $P /dev/vnd0 || exit 1
dd if=/dev/urandom of=/$P/big bs=1m count=$file 2>/dev/null || FAIL "dd"
cat /$P/big >/dev/null
cat /$P/big >/dev/null
sleep 10
want=$(($(free_mb) - arc / 8))
echo "free memory $(free_mb) MB, ARC limit $arc MB: the program takes $want MB"
# No core file: it fills /usr, the disk of the pool.
(ulimit -c 0; ./memeat $want)
status=$?
[ $status -eq 0 ] ||
    FAIL "the program that takes $want MB ended with status $status"
exit $fail
