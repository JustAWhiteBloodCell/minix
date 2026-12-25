#!/bin/sh
# After wait(2), the files of the child are closed, also the files of its
# file mappings (see exit_unmap.c). Make an MFS file system on a RAM disk
# with the file, then mount it and run the program, which unmounts it, many
# times.
# Arguments: the directory of the compiled exit_unmap program.

prog=$1/exit_unmap
runs=40
fail=0
busy=0

umount /dev/md0 >/dev/null 2>&1 || true
ramdisk 32768 /dev/md0 >/dev/null 2>&1
mkfs.mfs /dev/md0 >/dev/null 2>&1 || { echo "FAIL: mkfs.mfs"; exit 1; }
mount /dev/md0 /mnt >/dev/null 2>&1 || { echo "FAIL: mount"; exit 1; }
$prog make /mnt/f || { umount /dev/md0; exit 1; }
umount /dev/md0 >/dev/null 2>&1 || { echo "FAIL: umount after make"; exit 1; }
i=0
while [ $i -lt $runs ]; do
	mount /dev/md0 /mnt >/dev/null 2>&1 || { echo "FAIL: mount again"; exit 1; }
	out=$($prog run /mnt /mnt/f) || { echo "$out"; fail=1; break; }
	[ "$out" = BUSY ] && busy=$((busy+1))
	i=$((i+1))
done
if [ $busy -ne 0 ]; then
	echo "FAIL: $busy of $runs unmounts after wait(2) gave EBUSY"
	fail=1
fi
[ $fail = 0 ] && echo "exit_unmap: $runs unmounts after wait(2) pass"
exit $fail
