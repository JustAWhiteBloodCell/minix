#!/bin/sh
# Start the service drmtest_drv (the DRM test driver drmtest_drv.c on the
# DRM core of drm-kmod, LinuxKPI and the shim) on the DRM major, run the
# checks of drmtest.c on /dev/dri/card0, and stop the service. The node must
# have the edu device of QEMU ("-device edu").
#
# devfs gives /dev/dri/card0 while a driver serves the DRM major: minor 0 of
# DRM_MAJOR. The minor of a DRM device of the shim is its DRM minor
# (fbsdkpi_cdev_fixed_minors()). No other device may use the DRM major.
out="$PWD/drmtest.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
r=0
others=$(ls -lR /dev | grep "^c.* 140, " | grep -v -e " card0$" \
    -e " renderD128$")
if [ -n "$others" ]; then
	echo "FAIL: other devices use the DRM major 140:"
	echo "$others"
	r=1
fi
if ! minix-service up "$PWD/drmtest_drv" -args "$out" -major 140 \
    -config "$PWD/drmtest_drv.conf"; then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while [ ! -c /dev/dri/card0 ] && [ $n -lt 20 ]; do
	sleep 1; n=$((n+1))
done
if ! ls -l /dev/dri/card0 | grep -q "^crw-rw-rw-.* 140,  *0 "; then
	echo "FAIL: /dev/dri/card0 is not minor 0 of major 140:"
	ls -l /dev/dri/card0
	minix-service down drmtest_drv
	exit 1
fi
n=0
while ! grep -q -e minor -e FAIL "$out" && [ $n -lt 20 ]; do
	sleep 1; n=$((n+1))
done
if ! grep -q "^minor " "$out"; then
	echo "FAIL: the service wrote:"
	cat "$out"
	r=1
else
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
exit $r
