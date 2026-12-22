#!/bin/sh
# Start pool_drv as a server with a receive pool and as two clients, and
# check the results of the clients (see pool_drv.c).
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
}
if ! minix-service up "$PWD/pool_drv" -label pool_srv \
    -args "server $PWD/pool_srv.out" -config "$PWD/pool.conf"
then
	echo "FAIL: minix-service up of the server failed"
	exit 1
fi
# The second client runs on CPU 1 (pool_cpu1.conf), if there is one.
ncpu=$(sysctl -n hw.ncpu)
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
