#!/bin/sh
# Start the service i915_drv (the i915 driver of drm-kmod on the DRM core,
# LinuxKPI and the shim) on a node with no Intel GPU, check that it starts,
# and stop it. See i915_main.c.
out="$PWD/i915.out"
rm -f "$out" /dev/dri/card9
: > "$out"
chmod 666 "$out"
mkdir -p /dev/dri
mknod /dev/dri/card9 c 58 0
if ! minix-service up "$PWD/i915_drv" -args "$out" -dev /dev/dri/card9 \
    -config "$PWD/i915_drv.conf"; then
	echo "FAIL: minix-service up failed"
	rm -f /dev/dri/card9
	exit 1
fi
n=0
while ! grep -q -e started -e FAIL "$out" && [ $n -lt 20 ]; do
	sleep 1; n=$((n+1))
done
minix-service down i915_drv
rm -f /dev/dri/card9
if grep -q FAIL "$out" || ! grep -q "^started$" "$out"; then
	echo "FAIL: the service wrote:"
	cat "$out"
	exit 1
fi
echo "ok: the i915 driver starts with no Intel GPU"
