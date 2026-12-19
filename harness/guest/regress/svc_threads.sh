#!/bin/sh
# Start the service svc_threads, which starts 100 threads at the same
# time, and examine its result.
set -e
cc -static -D_MINIX_SYSTEM=1 -o svc_threads svc_threads.c -lsys -lpthread
out="$PWD/svc_threads.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
minix-service up "$PWD/svc_threads" -args "$out" \
	-config "$PWD/svc_threads.conf"
n=0
while ! grep -q -e ok -e FAIL "$out" && [ $n -lt 20 ]; do
	sleep 1; n=$((n+1))
done
minix-service down svc_threads || true
cat "$out"
grep -q '^ok' "$out"
