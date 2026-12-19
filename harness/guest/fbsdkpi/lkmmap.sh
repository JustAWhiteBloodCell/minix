#!/bin/sh
# Start the service lkmmap_drv (the Linux test driver lkmmap_drv.c on
# LinuxKPI, the PCI bus and the character driver of the shim) on
# /dev/lkmmap (major 59), run the checks of lkmmap_test.c, and stop the
# service. The node must have the edu device of QEMU ("-device edu").
out="$PWD/lkmmap.out"
rm -f "$out" /dev/lkmmap
: > "$out"
chmod 666 "$out"
mknod /dev/lkmmap c 59 0
chmod 666 /dev/lkmmap
if ! minix-service up "$PWD/lkmmap_drv" -args "$out" -dev /dev/lkmmap \
    -config "$PWD/lkmmap_drv.conf"; then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while ! grep -q -e minor -e FAIL "$out" && [ $n -lt 10 ]; do
	sleep 1; n=$((n+1))
done
r=0
minor=$(sed -n 's/^minor \([0-9]*\)$/\1/p' "$out")
if [ -z "$minor" ]; then
	echo "FAIL: the service wrote:"
	cat "$out"
	r=1
else
	# The shim gives minors in the order of make_dev(9).
	rm -f /dev/lkmmap
	mknod /dev/lkmmap c 59 "$minor"
	chmod 666 /dev/lkmmap
	./lkmmap_test || r=1
fi
minix-service down lkmmap_drv
grep FAIL "$out" && r=1
rm -f /dev/lkmmap
exit $r
