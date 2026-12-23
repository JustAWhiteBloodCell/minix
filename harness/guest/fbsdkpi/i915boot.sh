#!/bin/sh
# Check the start of i915 at boot. rc (/etc/usr/rc) must start i915 on a
# computer with an Intel display controller (PCI class 3/0 or 3/80, vendor
# 8086), unless rc.conf sets i915=NO. On a node with no Intel display
# controller (QEMU), i915 must not run: the consoles keep the frame buffer
# of the firmware.
#
# Root cause: rc started i915 only when rc.conf set i915=YES, and the
# default was "NO". A computer with an Intel GPU booted with the frame
# buffer of the firmware, and the consoles did not use i915.
i915=YES
[ -f /etc/rc.conf ] && . /etc/rc.conf
case "$i915" in
[Nn][Oo]) wanted=no ;;
*)	if grep -E '^[^ ]* 3/(0|80)/[^ ]* 8086:' /proc/pci >/dev/null; then
		wanted=yes
	else
		wanted=no
	fi
esac
if ps ax | grep -q '[/]usr/service/i915'; then
	running=yes
else
	running=no
fi
if [ $wanted = yes ] && [ $running = no ]; then
	echo "FAIL: an Intel display controller, but i915 does not run" \
	    "after the boot"
	exit 1
fi
if [ $wanted = no ] && [ $running = yes ]; then
	echo "FAIL: i915 runs, but rc must not start it (no Intel display" \
	    "controller, or i915=NO)"
	exit 1
fi
if [ $running = yes ] && [ ! -e /dev/dri/card0 ]; then
	echo "FAIL: i915 runs, but /dev/dri/card0 does not exist"
	exit 1
fi
echo "ok: i915 runs: $running"
