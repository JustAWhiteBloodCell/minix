#!/bin/sh
# Start the test service svc_vfsprio with RS, read its result file, and stop
# the service. The service runs with a priority above VFS on the CPU of VFS,
# and its threads call VFS while the leader keeps the CPU busy.
if [ ! -x svc_vfsprio ]; then
	cc -static -D_MINIX_SYSTEM=1 -o svc_vfsprio svc_vfsprio.c \
	    -lsys -lpthread || exit 1
fi
out="$PWD/svc_vfsprio.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
if ! minix-service up "$PWD/svc_vfsprio" -args "$out" \
    -config "$PWD/svc_vfsprio.conf"; then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while [ ! -s "$out" ] && [ $n -lt 30 ]; do sleep 1; n=$((n+1)); done
minix-service down svc_vfsprio
if [ ! -s "$out" ]; then
	echo "FAIL: the service wrote no result"
	exit 1
fi
cat "$out"
[ "$(cat "$out")" = ok ]
