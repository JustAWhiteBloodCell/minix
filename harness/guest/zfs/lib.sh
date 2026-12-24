# Functions of the ZFS checks: a pool "mxhpool" on the disks vnd0 to vnd3.
P=mxhpool
fail=0

FAIL()
{
	echo "FAIL: $*"
	fail=1
}

run()
{
	"$@" >/tmp/zfs.out 2>&1 && return 0
	FAIL "$*: status $?"
	cat /tmp/zfs.out
	return 1
}

cleanup()
{
	zpool destroy -f $P >/dev/null 2>&1
	for i in 0 1 2 3; do
		vndconfig -u vnd$i >/dev/null 2>&1
		rm -f /usr/tmp/zfsdisk$i
	done
}

# disks MB: make the four disks.
disks()
{
	cleanup
	trap cleanup 0
	for i in 0 1 2 3; do
		dd if=/dev/zero of=/usr/tmp/zfsdisk$i bs=1m count=1 \
		    seek=$(($1 - 1)) 2>/dev/null || exit 1
		run vndconfig vnd$i /usr/tmp/zfsdisk$i || exit 1
	done
}

# All the blocks of the pool have correct checksums.
scrub_check()
{
	run zpool scrub -w $P
	zpool status $P >/tmp/zfs.out
	grep "with 0 errors" /tmp/zfs.out >/dev/null &&
	    grep "No known data errors" /tmp/zfs.out >/dev/null || {
		FAIL "the scrub found errors"; cat /tmp/zfs.out; }
}

# The disk that came back with "zpool online" has all the data of the pool.
# zpool online only requests the resilver (spa_async_request), and "zpool
# wait -t resilver" sees only a resilver that has started: it can return
# before the resilver starts. A scrub to its end also makes the missing data
# of the disk empty (the DTL). A resilver that starts during the scrub stops
# the scrub, and a scrub does not start during a resilver; the second wait is
# for that resilver.
resilvered()
{
	run zpool wait -t resilver $P
	zpool scrub -w $P >/dev/null 2>&1
	run zpool wait -t resilver $P
}
