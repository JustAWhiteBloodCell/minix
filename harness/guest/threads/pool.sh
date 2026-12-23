#!/bin/sh
# Start pool_drv as a server with a receive pool and as two clients, and
# check the results of the clients (see pool_drv.c). With the argument
# "uneven", one CPU has fewer user processes than the others when the server
# starts: SCHED put all threads of the server on this CPU, and the clients on
# the other CPUs had no thread.
ncpu=$(sysctl -n hw.ncpu)
idle=
if [ "$1" = uneven ]; then
	# SCHED puts the processes on the CPUs in turn.
	i=0
	extra=
	while [ $i -lt $((10 * ncpu)) ]; do
		sleep 100 &
		if [ $((i % ncpu)) = 0 ]; then
			extra="$extra $!"
		else
			idle="$idle $!"
		fi
		i=$((i+1))
	done
	kill $extra
	wait $extra 2>/dev/null
fi
rm -f pool_srv.out pool_c1.out pool_c2.out
for f in pool_srv.out pool_c1.out pool_c2.out; do
	: > "$f"
	# The service runs as the user "service": it can write the file, but
	# it cannot make it.
	chmod 666 "$f"
done
stop() {
	for l in pool_c1 pool_c2 pool_srv; do
		minix-service down $l 2>/dev/null
	done
	[ -z "$idle" ] || { kill $idle; wait $idle; } 2>/dev/null
}
if ! minix-service up "$PWD/pool_drv" -label pool_srv \
    -args "server $PWD/pool_srv.out" -config "$PWD/pool.conf"
then
	echo "FAIL: minix-service up of the server failed"
	stop
	exit 1
fi
# The second client runs on CPU 1 (pool_cpu1.conf), if there is one.
for c in pool_c1 pool_c2; do
	conf=pool.conf
	[ $c = pool_c2 ] && [ "$ncpu" -gt 1 ] && conf=pool_cpu1.conf
	minix-service up "$PWD/pool_drv" -label $c \
	    -args "client $PWD/$c.out pool_srv $ncpu" -config "$PWD/$conf" ||
	    echo "FAIL: minix-service up of $c failed"
done
n=0
while ! { grep -q '^done$' pool_c1.out && grep -q '^done$' pool_c2.out; } &&
    [ $n -lt 30 ]; do
	sleep 1
	n=$((n+1))
done
stop
cat pool_srv.out pool_c1.out pool_c2.out
for f in pool_c1.out pool_c2.out; do
	grep -q '^done$' $f || echo "FAIL: client $f did not end"
done
grep -q '^leader: VFS calls done$' pool_srv.out ||
    echo "FAIL: the leader got no reply from VFS"
! grep -q 'FAIL' pool_srv.out pool_c1.out pool_c2.out
