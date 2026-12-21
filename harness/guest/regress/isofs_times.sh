#!/bin/sh
# Check that the modification times of a Rock Ridge ISO image are correct.
# makefs writes the TF entry, and the isofs server reads it. The directory
# and the file have an access time that is not the modification time, so
# that a change of order between the two shows. makefs reads the files, so
# the access times of the source change; the check does not compare them.

set -e
dir=/tmp/isofs_times
rm -rf $dir
mkdir -p $dir/src/D
echo data > $dir/src/f
sleep 2
# The modification times are now later than the access times.
echo data > $dir/src/D/f2
echo more >> $dir/src/f

/usr/sbin/makefs -t cd9660 -o rockridge $dir/img $dir/src >/dev/null
umount /dev/md0 >/dev/null 2>&1 || true
ramdisk $(expr $(wc -c < $dir/img) / 1024 + 1) /dev/md0 >/dev/null 2>&1
cat < $dir/img > /dev/md0
mount -t isofs /dev/md0 /mnt >/dev/null 2>&1

failures=0
for f in D f; do
	want=$(stat -f "%m" $dir/src/$f)
	got=$(stat -f "%m" /mnt/$f)
	if [ "$want" = "$got" ]; then
		echo "PASS  the ISO image has the modification time of $f"
	else
		echo "FAIL  the ISO image has the modification time of $f: $got, not $want"
		failures=$((failures + 1))
	fi
done

umount /dev/md0 >/dev/null 2>&1
rm -rf $dir
exit $failures
