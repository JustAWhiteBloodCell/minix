#!/bin/sh
# Starts the file server mount_source_fs and runs the checks of
# mount_source.c. A second server without a mount, ptyfs, uses no names.
D=/tmp/mount_source.dir
r=0
umount $D >/dev/null 2>&1
mkdir -p $D
for s in "$PWD/mount_source_fs -label msrcfs" "/service/ptyfs -label msrcpty"
do
	minix-service up $s -config "$PWD/mount_source.conf" || {
		echo "FAIL: minix-service up $s"; r=1; }
done
./mount_source msrcfs $D msrcpty || r=1
minix-service down msrcfs
minix-service down msrcpty
rmdir $D
exit $r
