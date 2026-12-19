#!/bin/sh
# Start the service drmtest_drv (the DRM test driver drmtest_drv.c on the
# DRM core of drm-kmod, LinuxKPI and the shim) on /dev/dri/card0 (major
# 58), run the checks of drmtest.c, and stop the service. The node must
# have the edu device of QEMU ("-device edu").
out="$PWD/drmtest.out"
rm -f "$out" /dev/dri/card0
: > "$out"
chmod 666 "$out"
mkdir -p /dev/dri
mknod /dev/dri/card0 c 58 0
chmod 666 /dev/dri/card0
if ! minix-service up "$PWD/drmtest_drv" -args "$out" -dev /dev/dri/card0 \
    -config "$PWD/drmtest_drv.conf"; then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while ! grep -q -e minor -e FAIL "$out" && [ $n -lt 20 ]; do
	sleep 1; n=$((n+1))
done
r=0
minor=$(sed -n 's/^minor \([0-9]*\)$/\1/p' "$out")
if [ -z "$minor" ]; then
	echo "FAIL: the service wrote:"
	cat "$out"
	r=1
else
	# The minor of the alias dri/card0 of the DRM device.
	rm -f /dev/dri/card0
	mknod /dev/dri/card0 c 58 "$minor"
	chmod 666 /dev/dri/card0
	./drmtest || r=1
	# The commit of the test reached the driver.
	if ! grep -q "CRTC enable: 1024x768" "$out" ||
	    ! grep -q "plane update: frame buffer" "$out"; then
		echo "FAIL: the mode set did not reach the driver:"
		cat "$out"
		r=1
	fi
fi
minix-service down drmtest_drv
grep FAIL "$out" && r=1
rm -f /dev/dri/card0
exit $r
