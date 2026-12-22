#!/bin/sh
# poolbench.sh CLIENTS...: for each number of clients, start the server and
# the clients of poolbench.c, one client on each CPU from CPU 0, and write
# the calls of each second of all clients together. The processes have a lower
# priority than the system services: else the threads of VFS on the CPUs of the
# clients do not run, and VFS waits for them.
SECONDS_RUN=3
SETTLE=3		# the seconds until all clients have started
dir=$(cd "$(dirname "$0")" && pwd)
out=/tmp/poolbench
mkdir -p $out; chmod 777 $out
conf() { printf 'service poolbench\n{\n\tipc ALL;\n\tpriority 10;\n%s};\n' "$1"; }
conf "" > $out/srv.conf
minix-service up "$dir/poolbench" -label pb_srv -args server \
    -config $out/srv.conf || exit 1
for n in "$@"; do
	rm -f $out/c*
	start=$(($(date +%s) + SETTLE + n / 2))
	i=0
	while [ $i -lt "$n" ]; do
		conf "	cpu $i;
" > $out/$i.conf
		: > $out/c$i; chmod 666 $out/c$i
		minix-service up "$dir/poolbench" -label pb_c$i \
		    -args "client $out/c$i pb_srv $start $SECONDS_RUN" \
		    -config $out/$i.conf
		i=$((i+1))
	done
	sleep $((SETTLE + n / 2 + SECONDS_RUN + 1))
	i=0
	while [ $i -lt "$n" ]; do
		minix-service down pb_c$i
		i=$((i+1))
	done
	cat $out/c* | awk -v n="$n" '/FAIL/ { print } { s += $1 }
	    END { printf "clients=%d calls/s=%d us/call=%.3f\n", n, s, n * 1e6 / s }'
done
minix-service down pb_srv
