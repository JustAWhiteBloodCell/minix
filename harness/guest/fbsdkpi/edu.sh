#!/bin/sh
# Start a PCI driver in a service, read its result file, and stop the
# service. The node must have the device of the driver: the edu device of
# QEMU ("-device edu") or the display device 1234:1111 (lkpi_vga_drv).
#
# Usage: edu.sh [NAME [ARG]]
# NAME is the service (default edu_drv: the FreeBSD driver edu.c). The
# program is ./NAME. The configuration is NAME without "_drv", with
# ".conf" (edu.conf, lkpi_edu.conf, lkpi_vga.conf). ARG is a second
# argument of the service.
name=${1:-edu_drv}
conf="$PWD/${name%_drv}.conf"
out="$PWD/${name%_drv}.out"
rm -f "$out"
: > "$out"
# The service runs as the user "service": it can write the file, but it
# cannot make it.
chmod 666 "$out"
if ! minix-service up "$PWD/$name" -args "$out${2:+ $2}" -config "$conf"
then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while ! grep -q '^done$' "$out" && [ $n -lt 15 ]; do sleep 1; n=$((n+1)); done
minix-service down "$name"
cat "$out"
grep -q '^done$' "$out" || { echo "FAIL: the service did not end"; exit 1; }
! grep -q '^FAIL' "$out"
