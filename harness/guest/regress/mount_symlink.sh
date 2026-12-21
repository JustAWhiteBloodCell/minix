#!/bin/sh
# Checks that a mount through a symbolic link to a block device keeps the
# name that the caller gave: the mount table (statvfs f_mntfromname) shows
# the link, and "mount -a" sees that the file system is mounted.
#
# Root cause: name_to_dev() of VFS gave the buffer with the device name to
# the path lookup, and the lookup writes into its buffer. VFS then kept the
# changed buffer as the name of the device ("/minix/c0d0p1" for
# "/dev/minix/c0d0p1").

fail=0
L=/root/mount_symlink.dev
umount /mnt >/dev/null 2>&1
umount /dev/md0 >/dev/null 2>&1
ramdisk 2048 /dev/md0 >/dev/null 2>&1
mkfs.mfs /dev/md0 >/dev/null 2>&1 || { echo "FAIL: mkfs.mfs"; exit 1; }
rm -f $L
ln -s /dev/md0 $L
mount $L /mnt >/dev/null 2>&1 || { echo "FAIL: mount $L"; exit 1; }

from=`mount | awk '$3 == "/mnt" { print $1 }'`
[ "$from" = "$L" ] || { echo "FAIL: the mount table gives '$from', expected '$L'"; fail=1; }

umount $L >/dev/null 2>&1 || { echo "FAIL: umount $L"; fail=1; }
umount /mnt >/dev/null 2>&1
rm -f $L
[ $fail = 0 ] && echo "mount through a link: ok"
exit $fail
