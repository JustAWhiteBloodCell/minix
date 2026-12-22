#!/bin/sh
# Run vfs_nested (see vfs_nested.c) on a disk in a file, on a disk in a file.
# The first image is not on the root file system (harness/guest/ufs/lib.sh).
D=/usr/tmp/vfs_nested.dir
cleanup() {
	umount $D/m1 >/dev/null 2>&1
	vndconfig -u vnd1 >/dev/null 2>&1
	umount $D/m0 >/dev/null 2>&1
	vndconfig -u vnd0 >/dev/null 2>&1
	rm -rf $D
}
# Make file $1 of $2 MB, and mount it as disk $3 on $4.
disk() {
	dd if=/dev/zero of=$1 bs=1048576 count=1 seek=`expr $2 - 1` 2>/dev/null &&
	vndconfig $3 $1 && mkfs.mfs /dev/$3 && mount -t mfs /dev/$3 $4 >/dev/null ||
	    { echo "FAIL: disk $3"; exit 1; }
}
cleanup
trap cleanup 0
mkdir -p $D/m0 $D/m1
disk $D/img 48 vnd0 $D/m0
disk $D/m0/img 24 vnd1 $D/m1
./vfs_nested 4 $D/m1 10 $D/m0 3
