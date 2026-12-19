#!/bin/sh
# Start the test driver memobj_phys_drv on /dev/mobjphys (major 61), run the
# checks of memobj_phys.c, and stop the driver. The node must have the edu
# device of QEMU ("-device edu").
out="$PWD/memobj_phys.out"
rm -f "$out" /dev/mobjphys
: > "$out"
chmod 666 "$out"
mknod /dev/mobjphys c 61 0
if ! minix-service up "$PWD/memobj_phys_drv" -args "$out" \
    -dev /dev/mobjphys -config "$PWD/memobj_phys_drv.conf"; then
	echo "FAIL: minix-service up failed"
	cat "$out"
	exit 1
fi
r=0
if ! grep -q "^ready$" "$out" || grep -q FAIL "$out"; then
	echo "FAIL: the driver wrote:"
	cat "$out"
	r=1
fi
./memobj_phys || r=1
minix-service down memobj_phys_drv
rm -f /dev/mobjphys
exit $r
