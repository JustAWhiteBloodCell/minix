#!/bin/sh
# Start Xorg with the intel driver (SNA) on i915, and connect a client.
# On a node with no Intel GPU or with no X11 sets the check does nothing.
#
# Root causes on a NUC (Skylake):
#   - SNA maps its batch buffer with the GEM mmap ioctl. The driver did not
#     clear the argument (VG_CLEAR clears it only with valgrind), thus the
#     flags field had a random value and i915 gave EINVAL. SNA then called
#     kgem_cleanup_cache() before its render functions were set, and Xorg
#     stopped with SIGSEGV at address 0.
#   - The GEM mmap ioctl uses vm_map_find(9). The shim did not map the
#     object and i915 gave the address 0 with success (see vmmap_test.c).
#   - The driver had no Kaby Lake IDs (for example 8086:5917, the T480).
#     It used its entry for an unknown GPU, with the generation -1, and not
#     the gen9 code paths (xsrc patch 0005).
log=/var/log/messages
X=/usr/X11R7
if ! grep -q "drmn0: \[drm\] Found " $log; then
	echo "skip: i915 found no Intel GPU"
	exit 0
fi
if [ ! -x $X/bin/Xorg ]; then
	echo "skip: no X11 sets"
	exit 0
fi
conf=/tmp/xintel.conf
xlog=/tmp/xintel.log
printf 'Section "Device"\n\tIdentifier "gpu"\n\tDriver "intel"\nEndSection\n' \
    > $conf
rm -f $xlog
$X/bin/Xorg :5 -config $conf -logfile $xlog -retro > /tmp/xintel.out 2>&1 \
    < /dev/null &
xpid=$!
r=0
i=0
# Wait at most 30 seconds for the server.
while [ $i -lt 30 ]; do
	if DISPLAY=:5 $X/bin/xdpyinfo > /tmp/xintel.dpy 2>&1; then
		break
	fi
	if ! kill -0 $xpid 2>/dev/null; then
		break
	fi
	sleep 1
	i=$((i + 1))
done
if ! grep -q "SNA initialized" $xlog; then
	echo "FAIL: SNA did not start:"
	grep -e "(EE)" -e "Fatal" -e "signal" -e "failed to mmap" $xlog | head -5
	r=1
fi
if grep -q "Unknown chipset" $xlog; then
	echo "FAIL: the intel driver does not know the GPU:" \
	    "$(grep '(--) PCI:\*' $xlog | head -1)"
	r=1
fi
if ! grep -q "dimensions:" /tmp/xintel.dpy; then
	echo "FAIL: xdpyinfo cannot connect to the server"
	r=1
fi
kill $xpid 2>/dev/null
wait $xpid 2>/dev/null
[ $r -eq 0 ] && echo "ok: Xorg runs with the intel driver: $(grep dimensions: /tmp/xintel.dpy)"
exit $r
