#!/bin/sh
# Start the test service rs_tls_srv with RS, read its result file, and stop
# the service. The service checks the aux vector that RS gives it.
cc -static -D_MINIX_SYSTEM=1 -o rs_tls_srv rs_tls_srv.c -lsys || exit 1
out="$PWD/rs_tls.out"
# The service runs as the user "service": it can write the file, but it
# cannot make it.
rm -f "$out"
: > "$out"
chmod 666 "$out"
minix-service up "$PWD/rs_tls_srv" -args "$out" \
	-config "$PWD/rs_tls_srv.conf" || exit 1
i=0
while [ ! -s "$out" ] && [ $i -lt 10 ]; do sleep 1; i=$((i+1)); done
minix-service down rs_tls_srv
if [ ! -s "$out" ]; then
	echo "FAIL the service wrote no result (it stopped at start)"
	exit 1
fi
cat "$out"
test "$(cat "$out")" = ok
