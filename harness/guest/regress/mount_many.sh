#!/bin/sh
# Checks that the system holds 900 mounts at the same time, and that VFS frees
# all of them when the file server ends.
#
# Root cause: the mount table of VFS and the mount tables of the file server
# libraries had 256 entries (FS_MAX_MOUNTS). Each ZFS dataset with a mount
# uses one entry, thus a pool with more than approximately 250 datasets could
# not mount all of them. FreeBSD and Linux have no fixed limit.
#
# The file server is multi_mount_fs: one server with all the mounts.
D=/tmp/mount_many.dir
N=900
r=0
mkdir -p $D
minix-service up "$PWD/multi_mount_fs" -label mmntfs \
    -config "$PWD/multi_mount.conf" || { echo "FAIL: service up"; r=1; }
./multi_mount mmntfs $D leave $N || r=1
minix-service down mmntfs
sleep 1
./multi_mount mmntfs $D gone $N || r=1
rm -rf $D
[ $r = 0 ] && echo "mount_many: $N mounts at the same time"
exit $r
