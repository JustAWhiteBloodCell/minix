#!/bin/sh
# On a node with no Intel GPU: start the test service i915_drv (i915_main.c,
# with all of i915), check that it starts, and stop it. Then start the
# installed i915 service, check that an open of its DRM device fails (no GPU
# has it), and stop the service.
out="$PWD/i915.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
if ! minix-service up "$PWD/i915_drv" -args "$out" -major 140 \
    -config "$PWD/i915_drv.conf"; then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while ! grep -q -e started -e FAIL "$out" && [ $n -lt 20 ]; do
	sleep 1; n=$((n+1))
done
minix-service down i915_drv
if grep -q FAIL "$out" || ! grep -q "^started$" "$out"; then
	echo "FAIL: the service wrote:"
	cat "$out"
	exit 1
fi
r=0
if ! minix-service up /usr/service/i915 -major 140; then
	echo "FAIL: minix-service up /usr/service/i915 failed"
	exit 1
fi
n=0
while [ ! -c /dev/drm/0 ] && [ $n -lt 20 ]; do
	sleep 1; n=$((n+1))
done
./i915open || r=1
minix-service down i915
[ $r = 0 ] && echo "ok: the i915 driver starts with no Intel GPU"
exit $r
