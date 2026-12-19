#!/bin/sh
# Start the service cdev_drv (the FreeBSD test driver cdev_drv.c and the
# character driver of the shim) on /dev/fbtest (major 62), run the checks
# of cdev_test.c on the minor that the service gives, and stop the
# service.
out="$PWD/cdev.out"
rm -f "$out" /dev/fbtest
: > "$out"
chmod 666 "$out"
mknod /dev/fbtest c 62 0
chmod 666 /dev/fbtest
if ! minix-service up "$PWD/cdev_drv" -args "$out" -dev /dev/fbtest \
    -config "$PWD/cdev_drv.conf"; then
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
	# The minor of fbtest is above 256: cdev_drv.c makes 300 devices
	# before it.
	rm -f /dev/fbtest
	mknod /dev/fbtest c 62 "$minor"
	chmod 666 /dev/fbtest
	./cdev_test || r=1
fi
minix-service down cdev_drv
grep FAIL "$out" && r=1
rm -f /dev/fbtest
exit $r
