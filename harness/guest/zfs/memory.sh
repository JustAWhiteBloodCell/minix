#!/bin/sh
# Checks that the ZFS service keeps its cache in its limit and gives memory
# back.
#
# Issue: after a read of a large file, the zfs service kept its memory, also
# after the destroy of the pool, and programs got SIGSEGV (VM had no free
# page). Root causes: the pages of the size classes of malloc(9) of
# libfbsdkpi never went back to VM; and the ARC got 5/8 of the memory.
#
# The check reads a file of half of the free memory twice. The memory of the
# zfs service (RSS) must stay below 1/8 of the memory (the limit of the ARC)
# and a margin for the other caches of ZFS. After the destroy of the pool,
# the zfs service must give most of its memory back in 30 s.
. ./lib.sh

# /proc/meminfo: page size, pages, free pages, largest free, cached.
mem_mb()
{
	awk '{ print int($2 * $1 / 1048576) }' /proc/meminfo
}

free_mb()
{
	awk '{ print int(($3 + $5) * $1 / 1048576) }' /proc/meminfo
}

zfs_rss_mb()
{
	ps -axo rss,comm | awk '$2 ~ /service\/zfs$/ { print int($1 / 1024) }'
}

zpool list >/dev/null	# starts the service
base=$(zfs_rss_mb)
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
# The dirty data of the last writes goes to the disk in some seconds.
sleep 10
rss=$(zfs_rss_mb)
echo "zfs service: $base MB before, $rss MB after the reads of a $file MB" \
    "file; ARC limit $arc MB"
[ $rss -le $((base + arc + 48)) ] ||
    FAIL "the zfs service has $rss MB, more than $base + $arc + 48 MB"
run zpool destroy $P
# The ARC frees the buffers of the pool in its own thread.
i=0
while after=$(zfs_rss_mb) && [ $after -gt $((base + 16)) ] && [ $i -lt 30 ]; do
	sleep 1
	i=$((i + 1))
done
echo "zfs service after the destroy of the pool: $after MB"
[ $after -le $((base + 16)) ] ||
    FAIL "the zfs service keeps $after MB after the destroy (it had $base MB)"
exit $fail
