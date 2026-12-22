#!/bin/sh
# Check that isofs reads a Rock Ridge link target only from its SL entry.
#
# isofs_link.c changes the length of the target in an image of makefs. The
# entry has 7 bytes for the name of the target. Root causes of the issues:
#
# * The check of the length did not count the 2 bytes of the header of the
#   component. With the length 9, the target got the first 2 bytes of the
#   next entry ("mxhlinkPD"). isofs must refuse this target.
# * When isofs refused a target (length 20), the inode had no target, and
#   readlink(2) used the null pointer: isofs stopped.
#
# With the length 7, the target must be "mxhlink": the next byte is not a
# null character.

dir=/tmp/isofs_link
rm -rf $dir
mkdir -p $dir/src || exit 1
echo data > $dir/src/f
ln -s mxhlinkabcd $dir/src/l
failures=0

check() {	# LENGTH TARGET
	cp $dir/img $dir/img2 && ./isofs_link $dir/img2 $1 || exit 1
	cat < $dir/img2 > /dev/md0
	if ! mount -t isofs /dev/md0 /mnt >/dev/null 2>&1; then
		echo "FAIL: length $1: the image does not mount"
		failures=$((failures + 1))
		return
	fi
	got=$(timeout 20 readlink /mnt/l)
	if [ "$got" = "$2" ]; then
		echo "ok: length $1: the target is '$got'"
	else
		echo "FAIL: length $1: the target is '$got', not '$2'"
		failures=$((failures + 1))
	fi
	if [ "$(timeout 20 cat /mnt/f)" != data ]; then
		echo "FAIL: length $1: isofs does not read files after readlink"
		failures=$((failures + 1))
	fi
	umount /dev/md0 >/dev/null 2>&1
}

/usr/sbin/makefs -t cd9660 -o rockridge $dir/img $dir/src >/dev/null || exit 1
umount /dev/md0 >/dev/null 2>&1
ramdisk $(expr $(wc -c < $dir/img) / 1024 + 1) /dev/md0 >/dev/null 2>&1

check 7 mxhlink
check 9 ""
check 20 ""

rm -rf $dir
test $failures = 0
