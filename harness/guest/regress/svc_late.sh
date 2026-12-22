#!/bin/sh
# Start a service with a thread, then a second service, and examine the
# result of the request of the thread to the second service (svc_late.c).
set -e
cc -static -D_MINIX_SYSTEM=1 -o svc_late svc_late.c -lsys -lpthread
out="$PWD/svc_late.out"
wait_for() {
	n=0
	while ! grep -q -e "$1" -e FAIL "$out" && [ $n -lt 12 ]; do
		sleep 1; n=$((n+1))
	done
}
rm -f "$out"
: > "$out"
chmod 666 "$out"
minix-service up "$PWD/svc_late" -label svc_late_thread \
	-args "thread $out" -config "$PWD/svc_late.conf"
wait_for ready
minix-service up "$PWD/svc_late" -label svc_late_server \
	-args server -config "$PWD/svc_late.conf"
wait_for ok
minix-service down svc_late_server || true
minix-service down svc_late_thread || true
cat "$out"
grep -q '^ok' "$out"
