#!/bin/sh
# fork(2) while a different thread waits in a page fault of a file mapping
# (see fork_pagein.c). The script makes an MFS file system on the RAM disk
# with the file, and mounts it again before each run, so that the pages of
# the file are not in the cache.
# Arguments: the directory of the compiled fork_pagein program.

prog=$1/fork_pagein
fail=0

umount /dev/md0 >/dev/null 2>&1 || true
ramdisk 16384 /dev/md0 >/dev/null 2>&1
mkfs.mfs /dev/md0 >/dev/null 2>&1 || { echo "FAIL: mkfs.mfs"; exit 1; }
mount /dev/md0 /mnt >/dev/null 2>&1 || { echo "FAIL: mount"; exit 1; }
$prog make /mnt/f || { echo "FAIL: make"; fail=1; }
umount /dev/md0 >/dev/null 2>&1 || { echo "FAIL: umount"; exit 1; }
for i in 1 2 3 4 5; do
	mount /dev/md0 /mnt >/dev/null 2>&1 || { echo "FAIL: mount again"; exit 1; }
	$prog run /mnt/f || fail=1
	umount /dev/md0 >/dev/null 2>&1 || { echo "FAIL: umount"; exit 1; }
done
exit $fail
