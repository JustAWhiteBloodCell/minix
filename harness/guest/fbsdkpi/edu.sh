#!/bin/sh
# Start the FreeBSD driver edu.c in the service edu_drv (edu_main.c), read
# its result file, and stop the service. The node must have the edu device
# of QEMU ("-device edu").
out="$PWD/edu.out"
rm -f "$out"
: > "$out"
# The service runs as the user "service": it can write the file, but it
# cannot make it.
chmod 666 "$out"
if ! minix-service up "$PWD/edu_drv" -args "$out" -config "$PWD/edu.conf"
then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while ! grep -q '^done$' "$out" && [ $n -lt 15 ]; do sleep 1; n=$((n+1)); done
minix-service down edu_drv
cat "$out"
grep -q '^done$' "$out" || { echo "FAIL: the service did not end"; exit 1; }
! grep -q '^FAIL' "$out"
