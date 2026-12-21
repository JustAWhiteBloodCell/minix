#!/bin/sh
# Start the test service svc_fqueue with RS, read its result file,
# and stop the service. See svc_fqueue.c.
out="$PWD/svc_fqueue.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
if ! minix-service up "$PWD/svc_fqueue" -args "$out" \
    -config "$PWD/svc_fqueue.conf"; then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while [ ! -s "$out" ] && [ $n -lt 10 ]; do sleep 1; n=$((n+1)); done
minix-service down svc_fqueue
if [ "$(cat "$out")" != ok ]; then
	cat "$out"
	[ -s "$out" ] || echo "FAIL: the service wrote no result"
	exit 1
fi
echo "ok: a new thread of a service has no queue of senders"
