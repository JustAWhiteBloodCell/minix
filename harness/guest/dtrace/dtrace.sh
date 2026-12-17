#!/bin/sh
# The checks of the dtrace suite. Usage: sh dtrace.sh CHECK
# Each check writes what it sees and exits with 0 if it passes.

PM_GETPID=4		# PM_BASE (0) + 4, see <minix/callnr.h>

# Start dtrace in the background with the script $1. Wait until the probes
# are on (the BEGIN probe writes "ready" to $out).
start() {
	out=/tmp/dtrace.out
	rm -f $out
	dtrace -q -o $out -n 'BEGIN { printf("ready\n"); }' -n "$1" &
	dtpid=$!
	i=0
	while ! grep -q ready $out 2>/dev/null; do
		i=$((i + 1))
		if [ $i -gt 30 ] || ! kill -0 $dtpid 2>/dev/null; then
			echo "dtrace did not start"
			cat $out 2>/dev/null
			return 1
		fi
		sleep 1
	done
}

# Stop dtrace with SIGTERM: the END probe fires. Do not use SIGINT: a
# shell that is not interactive starts a background command with SIGINT
# ignored, and dtrace(1) does not catch a signal that is ignored.
stop() {
	kill -TERM $dtpid
	wait $dtpid
	cat $out
}

case "$1" in
list)
	# The device is there and the providers give their probes.
	dtrace -l > /tmp/dtrace.list || exit 1
	for p in "ipc *kernel *send" "ipc *kernel *receive" \
	    "ipc *kernel *notify" "ipc *kernel *kcall" "ipc *kernel *kresult" \
	    "profile *profile-97" "dtrace *BEGIN"; do
		grep -q "$p" /tmp/dtrace.list || { echo "no probe '$p'"; exit 1; }
	done
	echo "$(wc -l < /tmp/dtrace.list) probes"
	;;
begin)
	# A program that exits at once.
	dtrace -q -n 'BEGIN { printf("x=%d\n", 6 * 7); exit(0); }' > /tmp/dtrace.out
	cat /tmp/dtrace.out
	grep -q "x=42" /tmp/dtrace.out
	;;
send)
	# Each getpid(2) of dtloop is one message to PM (endpoint 0).
	n=2000
	start "ipc:::send /execname == \"dtloop\" && arg1 == 0 && arg2 == $PM_GETPID/ { @n = count(); }
	    END { printa(\"sends=%@d\\n\", @n); }" || exit 1
	./dtloop $n
	stop
	sends=$(sed -n 's/^sends=//p' $out)
	echo "expected $n, got ${sends:-none}"
	[ "$sends" = $n ]
	;;
receive)
	# PM receives each message of dtloop: arg0 is the source endpoint.
	n=500
	start "ipc:::receive /execname == \"pm\" && arg2 == $PM_GETPID/ { @n[arg0] = count(); }
	    END { printa(\"%d %@d\\n\", @n); }" || exit 1
	./dtloop $n
	stop
	awk -v n=$n '$2 == n { f = 1 } END { exit !f }' $out
	;;
cpus)
	# Each CPU gives records to the aggregations. libdtrace reads the
	# buffers of the CPUs 0 to hw.ncpu - 1: hw.ncpu must be the number of
	# CPUs that run.
	ncpu=$(sysctl -n hw.ncpu)
	online=$(sysctl -n hw.ncpuonline)
	echo "hw.ncpu $ncpu, hw.ncpuonline $online"
	[ "$ncpu" = "$online" ] || exit 1
	# An idle CPU stops its clock and has no profile ticks: keep each CPU
	# busy.
	pids=
	i=0
	while [ $i -lt $online ]; do
		sh -c 'while :; do :; done' &
		pids="$pids $!"
		i=$((i + 1))
	done
	dtrace -q -n 'profile-100 { @[cpu] = count(); } tick-2s { printa("cpu %d %@d\n", @); exit(0); }' \
	    > /tmp/dtrace.out
	kill $pids
	cat /tmp/dtrace.out
	[ "$(grep -c '^cpu ' /tmp/dtrace.out)" = "$online" ]
	;;
bufsize)
	# The framework limits the buffer of each CPU to 1/128 of the physical
	# memory, divided by the number of CPUs. The driver must give the
	# framework the real memory size: else dtrace lowers the buffer size.
	dtrace -b 512k -n 'BEGIN { exit(0); }' > /tmp/dtrace.out 2>&1
	status=$?
	cat /tmp/dtrace.out
	[ $status = 0 ] && ! grep -q 'lowered' /tmp/dtrace.out
	;;
profile)
	# The profile provider fires: the rate is at most the clock frequency.
	dtrace -q -n 'profile-100 { @n = count(); } tick-1s { printa("ticks=%@d\n", @n); exit(0); }' \
	    > /tmp/dtrace.out
	cat /tmp/dtrace.out
	ticks=$(sed -n 's/^ticks=//p' /tmp/dtrace.out)
	[ -n "$ticks" ] && [ "$ticks" -gt 0 ]
	;;
*)
	echo "unknown check '$1'"
	exit 2
	;;
esac
