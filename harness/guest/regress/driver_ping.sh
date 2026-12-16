#!/bin/sh
# Check that the drivers answer the pings of RS while PM is busy. PM and VFS
# have a fixed priority. If the drivers have a lower priority, they do not run
# while PM has work all the time. On SMP, processes on another CPU can keep
# PM busy all the time. Then RS stops the drivers, because they do not answer
# its pings, and RS starts them again with a new process ID.
drivers() {
	ps ax | awk '$5 ~ /^\/service\/(random|e1000|virtio_blk)$/ \
	    { print $1, $5, $6 }' | sort
}
before=$(drivers)
if [ -z "$before" ]; then
	echo "FAIL  no drivers found"
	exit 1
fi
./pm_flood 6
# RS pings each 3 to 5 seconds. Give RS the time to act on a missed ping.
sleep 5
after=$(drivers)
if [ "$before" != "$after" ]; then
	echo "FAIL  RS started drivers again: before:" $before "after:" $after
	exit 1
fi
echo "PASS  the drivers answer the pings of RS while PM is busy"
