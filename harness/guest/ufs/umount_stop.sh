#!/bin/sh
# An unmount stops the UFS file server at once.
#
# umount(8) tells RS to stop the service of the file system. RS sends SIGTERM,
# and kills the service 2 to 3 seconds later if it did not stop. The message of
# the signal goes to a thread of the receive pool, which gives it to the leader.
# The leader must give it to SEF: if it drops the message, RS kills the file
# server at each unmount, and the server does not end in the normal way.
#
# The script mounts and unmounts a disk RUNS times, and permits LIMIT seconds
# for all runs.
. ./lib.sh
RUNS=8
LIMIT=8

disk 16
run newfs /dev/vnd0 || exit 1
start=$(date +%s)
i=0
while [ $i -lt $RUNS ]; do
	mnt
	run touch $M/file$i
	run umount $M || exit 1
	i=$((i + 1))
done
seconds=$(($(date +%s) - start))
[ $seconds -le $LIMIT ] ||
    FAIL "$RUNS mounts and unmounts took $seconds s (at most $LIMIT s)"
check_clean "after the last unmount"
[ $fail -eq 0 ] && echo "ok: $RUNS mounts and unmounts took $seconds s"
exit $fail
