#!/bin/sh
# Start the test service notify_time_srv, read its result file, and stop
# the service. The service checks that the time stamp of a notification is
# not before the tick that getticks(3) gave earlier.
cc -static -D_MINIX_SYSTEM=1 -o notify_time_srv notify_time_srv.c -lsys ||
    exit 1
out="$PWD/notify_time.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
minix-service up "$PWD/notify_time_srv" -args "$out" \
	-config "$PWD/notify_time_srv.conf" || exit 1
i=0
while [ ! -s "$out" ] && [ $i -lt 60 ]; do sleep 1; i=$((i+1)); done
minix-service down notify_time_srv
if [ ! -s "$out" ]; then
	echo "FAIL the service wrote no result"
	exit 1
fi
cat "$out"
test "$(cat "$out")" = ok
