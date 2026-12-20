#!/bin/sh
# Check the start of i915 on a computer with an Intel GPU, from the kernel
# log (/var/log/messages) of the boot. On a node with no Intel GPU (QEMU)
# the check does nothing.
#
# Root cause: i915 maps the IGD OpRegion of the firmware, which holds the
# video BIOS table (VBT). The address is in the configuration register
# ASLS of the GPU, not in a BAR, thus the PCI server did not give the area
# to i915: VM refused the mapping ("VM: unauthorized mapping"), i915 found
# no VBT and used wrong outputs (on a NUC: an eDP panel, "PPS state
# mismatch").
#
# The check also examines that i915 runs after its start: on a NUC it
# stopped at a NULL pointer when it found no PCH (see i915conf.sh).
#
# i915 must end its start ("Initialized i915") and get the interrupts of
# the GPU. The INTx line of the GPU of a NUC stays quiet: with no MSI in
# the shim, the first page flip of i915 got no interrupt ("flip_done timed
# out").
log=/var/log/messages
if ! grep -q "drmn0: \[drm\] Found " $log; then
	echo "skip: i915 found no Intel GPU"
	exit 0
fi
r=0
# The lines of the last start of i915.
start=$(grep -n "Got Intel graphics stolen memory" $log | tail -1 | cut -d: -f1)
lines=$(tail -n +"$start" $log)
if echo "$lines" | grep -q "VM: unauthorized mapping"; then
	echo "FAIL: VM refused a mapping of i915:"
	echo "$lines" | grep "VM: unauthorized mapping"
	r=1
fi
if echo "$lines" | grep -q "Failed to find VBIOS tables"; then
	echo "FAIL: i915 found no VBT"
	r=1
fi
if echo "$lines" | grep -q "VM: pagefault"; then
	echo "FAIL: i915 stopped at a page fault:"
	echo "$lines" | grep "VM: pagefault" | head -3
	r=1
fi
if [ ! -e /proc/service/i915 ]; then
	echo "FAIL: the i915 service does not run"
	r=1
fi
if ! echo "$lines" | grep -q "Initialized i915 "; then
	echo "FAIL: i915 did not end its start"
	r=1
fi
if echo "$lines" | grep -q "flip_done timed out"; then
	echo "FAIL: i915 got no interrupt for a page flip:"
	echo "$lines" | grep "flip_done timed out" | head -3
	r=1
fi
[ $r = 0 ] && echo "ok: i915 starts, maps the OpRegion, finds the VBT and gets interrupts"
exit $r
