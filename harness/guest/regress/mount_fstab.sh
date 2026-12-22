#!/bin/sh
# Checks "mount NAME": mount(1) takes the device, the type and the options of
# the file system from the entry of /etc/fstab with this mount point or device.
#
# Root cause: mount(1) read /etc/fstab only for "mount -a", which skips the
# entries with the option noauto (/boot of an installed system). With one name
# it printed only its usage.

fail=0
FSTAB=/etc/fstab
SAVED=/tmp/mount_fstab.saved
D=/tmp/mount_fstab.dir

FAIL() { echo "FAIL: $*"; fail=1; }
mounted() { mount | grep " on $D " >/dev/null; }

umount /dev/md0 >/dev/null 2>&1
ramdisk 2048 /dev/md0 >/dev/null 2>&1
mkfs.mfs /dev/md0 >/dev/null 2>&1 || { echo "FAIL: mkfs.mfs"; exit 1; }
mkdir -p $D
cp $FSTAB $SAVED || exit 1
trap 'umount $D >/dev/null 2>&1; cp $SAVED $FSTAB; rm -rf $SAVED $D' 0
echo "/dev/md0	$D	mfs	ro,noauto	0	0" >>$FSTAB

for name in $D /dev/md0
do
	mount $name >/dev/null 2>&1 || FAIL "mount $name"
	mounted || FAIL "mount $name did not mount the file system"
	touch $D/file 2>/dev/null && FAIL "mount $name: no option ro"
	umount $D >/dev/null 2>&1
done
mount /not/in/fstab >/dev/null 2>&1 && FAIL "mount of an unknown name"
mount none >/dev/null 2>&1 && FAIL "mount none"
mount -a >/dev/null 2>&1
mounted && FAIL "mount -a mounted an entry with noauto"

[ $fail = 0 ] && echo "mount from fstab: ok"
exit $fail
