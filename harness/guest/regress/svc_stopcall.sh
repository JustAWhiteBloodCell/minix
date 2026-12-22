#!/bin/sh
# Start a server and a client, and read the result of the client
# (svc_stopcall.c).
set -e
cc -static -D_MINIX_SYSTEM=1 -o svc_stopcall svc_stopcall.c -lsys
out="$PWD/svc_stopcall.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
minix-service up "$PWD/svc_stopcall" -label svc_stop_srv \
	-args "server $out" -config "$PWD/svc_stopcall.conf"
minix-service up "$PWD/svc_stopcall" -label svc_stop_cli \
	-args "client $out" -config "$PWD/svc_stopcall.conf"
n=0
while ! grep -q -e '^ok' -e FAIL "$out" && [ $n -lt 10 ]; do
	sleep 1; n=$((n+1))
done
minix-service down svc_stop_cli || true
minix-service down svc_stop_srv || true
cat "$out"
if ! grep -q -e '^ok' -e FAIL "$out"; then
	echo "FAIL: the client did not run after the reply"
	exit 1
fi
! grep -q FAIL "$out"
