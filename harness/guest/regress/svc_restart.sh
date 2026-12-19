#!/bin/sh
# Start the test service svc_restart_srv with RS. The service starts
# threads and crashes, then a thread of the next instance crashes; RS must
# restart it each time, and the third instance starts threads again and
# writes "restart ok". See svc_restart_srv.c.
if [ ! -x svc_restart_srv ]; then
	cc -static -D_MINIX_SYSTEM=1 -o svc_restart_srv svc_restart_srv.c \
	    -lsys -lpthread || exit 1
fi
out="$PWD/svc_restart.out"
# The service runs as the user "service": it can write the file, but it
# cannot make it.
rm -f "$out"
: > "$out"
chmod 666 "$out"
if ! minix-service up "$PWD/svc_restart_srv" -args "$out" \
    -config "$PWD/svc_restart_srv.conf"; then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while ! grep -q "^restart" "$out" && [ $n -lt 20 ]; do sleep 1; n=$((n+1)); done
minix-service down svc_restart_srv
expect="crash
thread crash
restart ok"
if [ "$(cat "$out")" != "$expect" ]; then
	echo "FAIL: the service wrote:"
	cat "$out"
	exit 1
fi
echo "ok: RS restarted the service with threads after a crash of a thread"
