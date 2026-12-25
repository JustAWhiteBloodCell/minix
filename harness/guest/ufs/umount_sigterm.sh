#!/bin/sh
# The last unmount after a SIGTERM gets its reply.
#
# At a system shutdown the UFS service gets SIGTERM before VFS unmounts its
# file system. The service then ends after the last unmount. A thread of the
# receive pool receives the unmount request and gives it to the leader. The
# leader did the unmount, saw no mount, and ended before the thread sent the
# reply: VFS got EDEADSRCDST and wrote "ignoring failed umount attempt".
#
# The script mounts the disk, tells RS to stop the service (RS sends SIGTERM,
# and does not start the service again), unmounts the disk, and waits until
# the service is gone, RUNS times. Busy processes on all CPUs make the thread
# of the pool wait for a CPU after the leader did the unmount: without them
# the window is too small to see. VFS must write no "failed umount" message
# to the log.
. ./lib.sh
RUNS=20
LOG=/var/log/messages

service() {
	ps -ax | awk '$5 == "/service/ufs" && $6 == "/dev/vnd0" { print $1 }'
}

disk 16
run newfs /dev/vnd0 || exit 1
hogs=
j=0
while [ $j -lt $((2 * $(sysctl -n hw.ncpu))) ]; do
	(while :; do :; done) >/dev/null 2>&1 &
	hogs="$hogs $!"
	j=$((j + 1))
done
trap 'kill $hogs; cleanup' 0
before=$(grep -c "failed umount" $LOG)
i=0
while [ $i -lt $RUNS ]; do
	mnt
	run touch $M/file$i
	[ -n "$(service)" ] || { FAIL "no UFS service for /dev/vnd0"; exit 1; }
	minix-service down fs_vnd0 &	# the reply comes when the service ends
	down=$!
	sleep 0.2
	run umount $M || exit 1
	n=0
	while [ -n "$(service)" ]; do
		[ $n -lt 50 ] || { FAIL "the service did not end"; exit 1; }
		sleep 0.1
		n=$((n + 1))
	done
	wait $down
	i=$((i + 1))
done
sleep 1		# syslogd writes the messages of the kernel
failed=$(($(grep -c "failed umount" $LOG) - before))
[ $failed -eq 0 ] ||
    FAIL "$failed of $RUNS unmounts after SIGTERM got no reply from the service"
check_clean "after the last unmount"
[ $fail -eq 0 ] && echo "ok: $RUNS unmounts after SIGTERM got their reply"
exit $fail
