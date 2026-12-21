#!/bin/sh
# The checks of the dtrace suite. Usage: sh dtrace.sh CHECK
# Each check writes what it sees and exits with 0 if it passes.

PM_GETPID=4		# PM_BASE (0) + 4, see <minix/callnr.h>
VM_PAGEFAULT=3327	# VM_RQ_BASE (0xC00) + 0xff, see <minix/com.h>
SYS_VMCTL=43		# the number of the kernel call, see <minix/com.h>
SYS_MEMSET=13		# the same
SYS_PHYSCOPY=16		# the same
VMCTL_VMINHIBIT_CLEAR=31	# the request of SYS_VMCTL, see <minix/com.h>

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
vmfaults)
	# For a page fault that only adds a page table entry (dtfault.c),
	# VM makes no kernel call on amd64: the trap of its next receive ends
	# the page fault (FAULTREC). On other architectures VM makes one
	# sys_vmctl(2) call (VMCTL_CLEAR_PAGEFAULT).
	n=4000
	if [ "$(uname -m)" = amd64 ]; then
		limit=$((n / 5))
	else
		limit=$((n * 3 / 2))
	fi
	start "ipc:::receive /execname == \"vm\" && arg2 == $VM_PAGEFAULT/ { @f = count(); }
	    ipc:::kcall /execname == \"vm\" && arg1 == $SYS_VMCTL/ { @c = count(); }
	    END { printa(\"faults=%@d\\n\", @f); printa(\"vmctl=%@d\\n\", @c); }" || exit 1
	./dtfault $n
	stop
	faults=$(sed -n 's/^faults=//p' $out)
	vmctl=$(sed -n 's/^vmctl=//p' $out)
	echo "$n pages: ${faults:-no} page faults, ${vmctl:-no} sys_vmctl calls of VM"
	[ "${faults:-0}" -ge $n ] && [ "${vmctl:-0}" -le $limit ]
	;;
vmclear)
	# On amd64, VM clears and copies pages through its direct map of
	# physical memory, without SYS_MEMSET and SYS_PHYSCOPY. A fork, exec
	# and exit needs approximately 24 clears and 9 copies of pages.
	if [ "$(uname -m)" != amd64 ]; then
		echo "VM clears pages with SYS_MEMSET on $(uname -m)"
		exit 0
	fi
	n=200
	start "ipc:::kcall /execname == \"vm\" && (arg1 == $SYS_MEMSET || arg1 == $SYS_PHYSCOPY)/ { @c = count(); }
	    END { printa(\"calls=%@d\\n\", @c); }" || exit 1
	i=0
	while [ $i -lt $n ]; do /bin/echo >/dev/null; i=$((i + 1)); done
	stop
	calls=$(sed -n 's/^calls=//p' $out)
	echo "$n fork and exec cycles: ${calls:-0} SYS_MEMSET and SYS_PHYSCOPY calls of VM"
	[ "${calls:-0}" -le $((n / 10)) ]
	;;
vminhibit)
	# VM stops a space before it changes a present entry of its page
	# table, and lets it run again after the request. A space with one
	# process that waits for VM (a page fault, a request to VM) needs no
	# stop: the kernel only makes the CPUs flush their TLBs. A fork, exec
	# and exit needs approximately 3 stops then, and 23 if VM stops each
	# space.
	if ! sysctl -n hw.ncpu | grep -qv '^1$'; then
		echo "VM stops no space on 1 CPU"
		exit 0
	fi
	n=200
	start "ipc:::kcall /execname == \"vm\" && arg1 == $SYS_VMCTL && arg3 == $VMCTL_VMINHIBIT_CLEAR/ { @c = count(); }
	    END { printa(\"stops=%@d\\n\", @c); }" || exit 1
	i=0
	while [ $i -lt $n ]; do /bin/echo >/dev/null; i=$((i + 1)); done
	stop
	stops=$(sed -n 's/^stops=//p' $out)
	echo "$n fork and exec cycles: ${stops:-0} stops of a space by VM"
	[ "${stops:-0}" -le $((n * 8)) ]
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
	# framework the real memory size and the number of CPUs: else dtrace
	# lowers a buffer of 80 % of the limit.
	mem=$(sysctl -n hw.physmem64)
	ncpu=$(sysctl -n hw.ncpu)
	kb=$((mem / 128 / ncpu / 1024 * 8 / 10))
	echo "memory $mem, $ncpu CPUs, buffer ${kb}k"
	dtrace -b ${kb}k -n 'BEGIN { exit(0); }' > /tmp/dtrace.out 2>&1
	status=$?
	cat /tmp/dtrace.out
	[ $status = 0 ] && ! grep -q 'lowered' /tmp/dtrace.out
	;;
stacks)
	# The kernel writes the stacks when ipc:::send fires. dtustack makes
	# one getpid(2) from main, level1, level2 and level3, and exits before
	# the driver reads the record. ustack() must have the return addresses
	# in level2, level1 and main, in this order, and stack() kernel frames.
	start "ipc:::send /execname == \"dtustack\" && arg1 == 0 && arg2 == $PM_GETPID/
	    { printf(\"kstack\\n\"); stack(); printf(\"ustack\\n\"); ustack(); }" || exit 1
	./dtustack
	stop
	nm -n dtustack | awk '$2 ~ /^[tT]$/ { print $1, $3 }' > /tmp/dtustack.syms
	awk '
	function hex(s,   i, c, v) {
		sub(/^0x/, "", s); v = 0
		for (i = 1; i <= length(s); i++) {
			c = index("0123456789abcdef", tolower(substr(s, i, 1)))
			if (c == 0) return -1
			v = v * 16 + c - 1
		}
		return v
	}
	NR == FNR { addr[n] = hex($1); name[n++] = $2; next }
	/^kstack/ { part = "k"; next }
	/^ustack/ { part = "u"; next }
	part == "k" && NF > 0 { kframes++ }
	part == "u" && NF > 0 {
		f = ""
		if ($1 ~ /`/) {
			f = $1; sub(/.*`/, "", f); sub(/\+.*/, "", f)
		} else if ((a = hex($1)) >= 0) {
			for (i = 0; i < n; i++)
				if (addr[i] <= a) f = name[i]
		}
		gsub(/^_/, "", f)
		if (f != "") ufuncs = ufuncs " " f
	}
	END {
		print "kernel frames:", kframes + 0
		print "user functions:" ufuncs
		ok = (kframes > 0) && (ufuncs ~ / level2 level1 main/)
		exit !ok
	}' /tmp/dtustack.syms $out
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
