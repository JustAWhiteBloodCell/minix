#!/bin/sh
# Check that fsck repairs an ext2 file system that has the type "ext2" in
# /etc/fstab or in "fsck -t ext2".
#
# The ext2 server marks the file system as not clean when it mounts it,
# and does not mount a file system that is not clean. After a power cut
# while /boot is mounted, only fsck can mark it clean again. Root cause:
# fsck runs the program fsck_TYPE, and MINIX calls the type "ext2" (the
# name of its server), but the checker is fsck_ext2fs. fsck then did not
# find a checker, and the start of the system did not repair /boot.
fail=0
img=/tmp/fsck_ext2.img
dirty=/tmp/fsck_ext2.dirty
mnt=/tmp/fsck_ext2.mnt

cleanup() {
	umount $mnt 2>/dev/null
	vnconfig -u vnd1 2>/dev/null
	vnconfig -u vnd0 2>/dev/null
	rm -rf $img $dirty $mnt
}
cleanup
mkdir $mnt
dd if=/dev/zero of=$img bs=1m count=8 2>/dev/null
vnconfig vnd0 $img && newfs_ext2fs /dev/vnd0 >/dev/null 2>&1 ||
    { echo "FAIL: cannot make an ext2 file system"; cleanup; exit 1; }
# A copy of the image while it is mounted read-write is not clean.
mount -t ext2 /dev/vnd0 $mnt >/dev/null && echo data >$mnt/f && sync &&
    cp $img $dirty && umount $mnt >/dev/null ||
    { echo "FAIL: cannot mount the new ext2 file system"; cleanup; exit 1; }
vnconfig vnd1 $dirty || { echo "FAIL: vnconfig"; cleanup; exit 1; }

if mount -t ext2 /dev/vnd1 $mnt >/dev/null 2>&1; then
	echo "FAIL: the ext2 server mounts a file system that is not clean"
	umount $mnt >/dev/null
	fail=1
fi
fsck -p -t ext2 /dev/vnd1 >/tmp/fsck_ext2.out 2>&1
status=$?
if [ $status -ne 0 ]; then
	echo "FAIL: fsck -p -t ext2 exits with $status:"
	cat /tmp/fsck_ext2.out
	fail=1
fi
if mount -t ext2 /dev/vnd1 $mnt >/dev/null 2>&1; then
	grep -q data $mnt/f || { echo "FAIL: the file is not there"; fail=1; }
else
	echo "FAIL: the file system does not mount after fsck -p -t ext2"
	fail=1
fi
rm -f /tmp/fsck_ext2.out
cleanup
exit $fail
