#!/bin/sh
# Starts the file server multi_mount_fs, without and with threads, and runs the
# checks of multi_mount.c. The server ends with its mounts in place: a mount and
# the root directory must work after that. The second server needs the mount table
# slots and the pseudo-devices that the first one had.
# Then the server ends while VFS uses it: during its first mount, and while
# requests wait for it. RS does not start it again (-f).
D=/tmp/multi_mount.dir
r=0
mkdir -p $D
for a in "" "-args threads"
do
	minix-service up "$PWD/multi_mount_fs" -label mmntfs $a \
	    -config "$PWD/multi_mount.conf" || { echo "FAIL: service up"; r=1; }
	./multi_mount mmntfs $D checks || r=1
	./multi_mount mmntfs $D leave || r=1
	minix-service down mmntfs
	sleep 1
	./multi_mount mmntfs $D gone || r=1
done
for m in endmount endqueue endqueue endqueue
do
	minix-service -f up "$PWD/multi_mount_fs" -label mmntfs \
	    -config "$PWD/multi_mount.conf" || { echo "FAIL: service up"; r=1; }
	./multi_mount mmntfs $D $m || r=1
done
rm -rf $D
exit $r
