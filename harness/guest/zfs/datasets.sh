#!/bin/sh
# Checks mounts of several datasets at the same time. One service has all of
# them, and each dataset has the same numbers for its files: VFS, VM and the
# service must not take a file of one dataset for a file of another one.
. ./lib.sh
disks 256
M=/$P
N=8

mounts()
{
	mount | grep -c "^$P.* type zfs"
}

run zpool create -f $P /dev/vnd0 || exit 1
i=0
while [ $i -lt $N ]; do
	run zfs create $P/d$i || exit 1
	# One page for cmp(1), which maps the files.
	jot -b "dataset $i" 400 >$M/d$i/file
	i=$((i + 1))
done
run zfs create $P/d0/inner
[ "$(mounts)" = $((N + 2)) ] || FAIL "$(mounts) mounts, not $((N + 2))"

# The files have the same number and the same size, and different data.
set -- $(ls -i $M/d1/file) && ino1=$1
set -- $(ls -i $M/d2/file) && ino2=$1
[ "$ino1" = "$ino2" ] || echo "note: the files have the numbers $ino1, $ino2"
[ "$(stat -f %d $M/d1/file)" != "$(stat -f %d $M/d2/file)" ] ||
    FAIL "two datasets have the same device number"
check_data()
{
	for i in $*; do
		jot -b "dataset $i" 400 >/tmp/zfs.want
		cmp /tmp/zfs.want $M/d$i/file || FAIL "wrong data in d$i"
	done
}
check_data 0 1 2 3 4 5 6 7
cmp -s $M/d1/file $M/d2/file && FAIL "cmp finds no difference of d1 and d2"

# Processes write to all datasets at the same time.
i=0
pids=
while [ $i -lt $N ]; do
	(
		j=0
		while [ $j -lt 40 ]; do
			echo "$i $j" >$M/d$i/f$j || exit 1
			mv $M/d$i/f$j $M/d$i/g$j || exit 1
			[ "$(cat $M/d$i/g$j)" = "$i $j" ] || exit 1
			j=$((j + 1))
		done
	) &
	pids="$pids $!"
	i=$((i + 1))
done
for p in $pids; do
	wait $p || FAIL "a process with files in a dataset"
done

# mv(1) copies the file, because rename(2) between mounts gives EXDEV.
mv $M/d1/g1 $M/d2/from1 || FAIL "mv between two datasets"
[ "$(cat $M/d2/from1)" = "1 1" ] || FAIL "wrong data after mv"

# The service refuses a second mount of a dataset.
mkdir -p /tmp/zfs.second
mount -t zfs $P/d1 /tmp/zfs.second >/dev/null 2>&1 &&
    { FAIL "a second mount of a dataset"; umount /tmp/zfs.second; }

# The other mounts stay when one ends.
run zfs unmount $P/d3
[ ! -e $M/d3/file ] || FAIL "d3 is still mounted"
check_data 0 1 2 4 5 6 7
run zfs mount $P/d3
check_data 3
run zfs snapshot -r $P@all
echo new >$M/d4/file
run zfs rollback $P/d4@all
check_data 3 4 5
run zfs destroy -r $P/d5
[ ! -e $M/d5 ] || FAIL "d5 is still there"

run zpool export $P
[ "$(mounts)" = 0 ] || FAIL "$(mounts) mounts after the export"
run zpool import -d /dev $P
[ "$(mounts)" = $((N + 1)) ] || FAIL "$(mounts) mounts after the import"
check_data 0 1 2 3 4 6 7
scrub_check
exit $fail
