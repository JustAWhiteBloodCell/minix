#!/bin/sh
# Start the test service svc_threadtls with RS, read its result file, and
# stop the service. Each new thread of the service reads its TLS at once.
# A thread that runs with a TLS base of 0 gets SIGSEGV, and the service
# stops without a result.
if [ ! -x svc_threadtls ]; then
	cc -static -D_MINIX_SYSTEM=1 -o svc_threadtls svc_threadtls.c \
	    -lsys -lpthread || exit 1
fi
out="$PWD/svc_threadtls.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
if ! minix-service up "$PWD/svc_threadtls" -args "$out" \
    -config "$PWD/svc_threadtls.conf"; then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while [ ! -s "$out" ] && [ $n -lt 60 ]; do
	ps ax | grep -q '[s]vc_threadtls' || break
	sleep 1
	n=$((n+1))
done
minix-service down svc_threadtls 2>/dev/null
if [ ! -s "$out" ]; then
	echo "FAIL: the service stopped without a result: a new thread ran" \
	    "before its TLS base was set (SIGSEGV at %fs:0)"
	exit 1
fi
cat "$out"
[ "$(cat "$out")" = ok ]
