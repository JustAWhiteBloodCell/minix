#!/bin/sh
# Start the test service svc_iopl with RS, read its result file, and
# stop the service. Each thread of the service checks its I/O privilege
# level. A thread without it gets SIGSEGV at a port instruction, and the
# service stops without a result.
if [ ! -x svc_iopl ]; then
	cc -static -D_MINIX_SYSTEM=1 -o svc_iopl svc_iopl.c \
	    -lsys -lpthread || exit 1
fi
out="$PWD/svc_iopl.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
if ! minix-service up "$PWD/svc_iopl" -args "$out" \
    -config "$PWD/svc_iopl.conf"; then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while [ ! -s "$out" ] && [ $n -lt 60 ]; do
	ps ax | grep -q '[s]vc_iopl' || break
	sleep 1
	n=$((n+1))
done
minix-service down svc_iopl 2>/dev/null
if [ ! -s "$out" ]; then
	echo "FAIL: the service stopped without a result: a thread had no" \
	    "I/O privilege level (SIGSEGV at a port instruction)"
	exit 1
fi
cat "$out"
[ "$(cat "$out")" = ok ]
