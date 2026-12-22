#!/bin/sh
# An unmount stops the file server at once.
#
# umount(8) tells RS to stop the service of the file system. RS sends SIGTERM,
# and kills the service some seconds later if it did not stop. A file server with
# a pool of threads gets the message of the signal in one of its threads, and must
# give it to SEF. If the server drops the message, each unmount takes 2 to 3
# seconds, and the server does not end in the normal way.
#
# The script mounts and unmounts a RAM disk RUNS times, and permits LIMIT seconds
# for all runs.

RUNS=8
LIMIT=6

umount /dev/md0 >/dev/null 2>&1 || true
ramdisk 4096 /dev/md0 >/dev/null 2>&1
mkfs.mfs /dev/md0 >/dev/null 2>&1 || { echo "FAIL: mkfs.mfs"; exit 1; }
start=$(date +%s)
i=0
while [ $i -lt $RUNS ]; do
	mount /dev/md0 /mnt >/dev/null 2>&1 || { echo "FAIL: mount"; exit 1; }
	ls /mnt >/dev/null || { echo "FAIL: ls"; exit 1; }
	umount /dev/md0 >/dev/null 2>&1 || { echo "FAIL: umount"; exit 1; }
	i=$((i+1))
done
seconds=$(($(date +%s) - start))
if [ $seconds -gt $LIMIT ]; then
	echo "FAIL: $RUNS mounts and unmounts took $seconds s (at most $LIMIT s)"
	exit 1
fi
echo "ok: $RUNS mounts and unmounts took $seconds s"
