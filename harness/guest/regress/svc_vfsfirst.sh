#!/bin/sh
# Start the test service svc_vfsfirst with RS, read its result file, and
# stop the service. Each new thread of the service calls VFS at once.
if [ ! -x svc_vfsfirst ]; then
	cc -static -D_MINIX_SYSTEM=1 -o svc_vfsfirst svc_vfsfirst.c \
	    -lsys -lpthread || exit 1
fi
out="$PWD/svc_vfsfirst.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
if ! minix-service up "$PWD/svc_vfsfirst" -args "$out" \
    -config "$PWD/svc_vfsfirst.conf"; then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while [ ! -s "$out" ] && [ $n -lt 60 ]; do sleep 1; n=$((n+1)); done
minix-service down svc_vfsfirst
if [ ! -s "$out" ]; then
	echo "FAIL: the service wrote no result"
	exit 1
fi
cat "$out"
[ "$(cat "$out")" = ok ]
