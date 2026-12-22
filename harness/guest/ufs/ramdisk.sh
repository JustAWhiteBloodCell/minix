#!/bin/sh
# Checks UFS on the RAM disk: newfs, mount, write, unmount, mount, read,
# unmount, fsck_ffs. It needs no compiler and no other file, so that it also
# runs on a real computer (harness/netboot/hwtest.py).
#
# The script writes only to /dev/md0, the RAM disk of the memory driver, and
# it takes no argument. It stops before it writes if /dev/md0 is not device
# 1,0 (the driver "memory", minor 0) or if the RAM disk is in use. Thus it
# cannot write to a disk of the computer.
#
# "ramdisk SIZE" without a device must use /dev/md0: devfs has no /dev/ram.
PATH=/sbin:/usr/sbin:/bin:/usr/bin
export PATH
DEV=/dev/md0
KB=32768
D=/tmp/ufs_ramdisk.$$
M=$D/mnt
fail=0
FAIL() { echo "FAIL: $*"; fail=1; }
stop() { FAIL "$*"; exit 1; }

ls -l $DEV | awk '/^b/ && $5 == "1," && $6 == "0" { ok = 1 }
    END { exit !ok }' || stop "$DEV is not the RAM disk: `ls -l $DEV`"
mount | grep "^$DEV " && stop "$DEV is mounted"
[ `dd if=$DEV bs=512 count=1 2>/dev/null | wc -c` -eq 0 ] ||
    stop "$DEV is in use (its size is not 0)"

cleanup() {
	umount $M >/dev/null 2>&1
	ramdisk 0 $DEV >/dev/null 2>&1
	rm -rf $D
}
trap cleanup 0
trap 'exit 1' 1 2 15
mkdir -p $M || stop "mkdir"

run() {
	"$@" >$D/out 2>&1 || { cat $D/out; stop "$*"; }
}

# Mount the RAM disk. Without the mount, the files go to the root file system.
mnt() {
	run mount -t ufs $DEV $M
	mount | grep "^$DEV on $M type ufs" >/dev/null || stop "no mount on $M"
}

run ramdisk $KB
run newfs -O 2 $DEV
mnt
# 4 MB of data that is not the same in each block, and small files.
dd if=/dev/urandom of=$D/data bs=65536 count=64 2>/dev/null || stop "dd"
run cp $D/data $M/data
run mkdir $M/dir
for i in 1 2 3 4 5 6 7 8 9 10; do
	echo "file $i" >$M/dir/$i || FAIL "write of file $i"
done
run rm $M/dir/5
run umount $M

# The second mount reads from the disk, not from the cache of the first.
mnt
cmp $D/data $M/data || FAIL "the data is different after the mount"
[ "`cat $M/dir/10`" = "file 10" ] || FAIL "file 10 is different"
[ `ls $M/dir | wc -l` -eq 9 ] || FAIL "not 9 files: `ls $M/dir`"
run umount $M

# With -n the status is 0 also after an error; a line for an error has words
# in capitals.
run fsck_ffs -n -f $DEV
if grep -E 'UNREF|WRONG|BAD|INCORRECT|DUP|MISSING|SALVAGE|UNALLOCATED|WERE MODIFIED|MARKED DIRTY' $D/out
then	FAIL "fsck_ffs finds an error"
fi
[ $fail -eq 0 ] && echo "ok: UFS on $DEV, $KB KB"
exit $fail
