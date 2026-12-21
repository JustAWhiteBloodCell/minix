#!/bin/sh
# Start the service drmtest_drv (the DRM test driver drmtest_drv.c on the
# DRM core of drm-kmod, LinuxKPI and the shim) on the DRM major, run the
# checks of drmtest.c on /dev/dri/card0, and stop the service. The node must
# have the edu device of QEMU ("-device edu").
#
# The shim publishes the devices of the driver (make_dev(9)) for devfs: the
# DRM core makes the devices drm/0 to drm/255, and the aliases dri/card0
# and dri/renderD128 (make_dev_alias(9)). devfs shows a device as a node of
# the major of the driver, and an alias as a link, as FreeBSD does. The
# driver has no render node (no DRIVER_RENDER), thus no dri/renderD128. The
# minor of a DRM device of the shim is its DRM minor
# (fbsdkpi_cdev_fixed_minors()). When the driver stops, the nodes go. No
# other device may use the DRM major.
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
if ! ls -l /dev/drm/0 | grep -q "^crw-rw---- .* root  *video  *140,  *0 " ||
    ! ls -l /dev/drm/128 | grep -q "^crw-rw---- .* root  *video  *140,  *128 "
then
	echo "FAIL: /dev/drm/0 and /dev/drm/128 are not minors 0 and 128 of" \
	    "major 140, mode 0660, group video:"
	ls -l /dev/drm/0 /dev/drm/128
	r=1
fi
if [ "$(readlink /dev/dri/card0)" != "../drm/0" ] ||
    [ -e /dev/dri/renderD128 ]; then
	echo "FAIL: /dev/dri must have only the link card0 to ../drm/0:"
	ls -l /dev/dri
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
n=0
while [ -e /dev/drm ] && [ $n -lt 10 ]; do
	sleep 1; n=$((n+1))
done
if [ -e /dev/drm ] || [ -e /dev/dri ]; then
	echo "FAIL: the nodes of the driver stay after its stop:"
	ls -l /dev/drm /dev/dri
	r=1
fi
grep FAIL "$out" && r=1
exit $r
