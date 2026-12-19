#!/bin/sh
# Start the service vmmap_drv (the FreeBSD test driver vmmap_drv.c, the
# PCI bus and the character driver of the shim) on /dev/fbvmmap (major
# 60), run the checks of vmmap_test.c, and stop the service. The node must
# have the edu device of QEMU ("-device edu").
out="$PWD/vmmap.out"
rm -f "$out" /dev/fbvmmap
: > "$out"
chmod 666 "$out"
mknod /dev/fbvmmap c 60 0
chmod 666 /dev/fbvmmap
if ! minix-service up "$PWD/vmmap_drv" -args "$out" -dev /dev/fbvmmap \
    -config "$PWD/vmmap_drv.conf"; then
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
	rm -f /dev/fbvmmap
	mknod /dev/fbvmmap c 60 "$minor"
	chmod 666 /dev/fbvmmap
	./vmmap_test || r=1
fi
minix-service down vmmap_drv
grep FAIL "$out" && r=1
rm -f /dev/fbvmmap
exit $r
