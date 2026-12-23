#!/bin/sh
# The server of the root file system reads and writes a block device that no
# file system has mounted, also in parts of a sector.
#
# Root cause of the issue: VFS sends the requests of all block devices that
# are not mounted to the server of the root file system (v_bfs_e is
# ROOT_FS_E, minix/servers/vfs/open.c). With / on UFS, the ufs service did
# only the requests of its own disk (fs_bread() in libfbsdvfs/service.c gave
# EINVAL for a different device). Thus dd(1), newfs(8), fsck and the
# transfer disk of the harness failed with "Invalid argument".

fail=0

FAIL()
{
	echo "FAIL: $*"
	fail=1
}

T=/tmp/root_bdev.$$
cleanup() {
	ramdisk 0 >/dev/null 2>&1
	rm -rf $T
}
trap cleanup 0
mkdir -p $T || exit 1

echo "/ is on $(mount | awk '$3 == "/" { print $5 }')"
ramdisk 1024 >/dev/null || { echo "FAIL: ramdisk 1024"; exit 1; }

# Complete sectors.
dd if=/dev/urandom of=$T/data bs=4096 count=16 2>/dev/null
if dd if=$T/data of=/dev/md0 bs=4096 2>$T/err; then
	dd if=/dev/md0 of=$T/back bs=4096 count=16 2>>$T/err
	cmp -s $T/data $T/back || FAIL "the data read back is not the data written"
else
	FAIL "dd to /dev/md0: $(cat $T/err)"
fi

# A write and a read that start and end in a sector.
printf 'middle-of-a-sector' >$T/part
dd if=$T/part of=/dev/md0 bs=1 seek=700 conv=notrunc 2>/dev/null ||
    FAIL "a write of 18 bytes at byte 700"
got=$(dd if=/dev/md0 bs=1 skip=700 count=18 2>/dev/null)
[ "$got" = middle-of-a-sector ] || FAIL "read at byte 700: '$got'"
# The bytes around the write did not change.
dd if=/dev/md0 bs=1 count=700 of=$T/got 2>/dev/null
dd if=$T/data bs=1 count=700 of=$T/exp 2>/dev/null
cmp -s $T/got $T/exp || FAIL "the bytes before the write changed"
dd if=/dev/md0 bs=1 skip=718 count=1000 of=$T/got 2>/dev/null
dd if=$T/data bs=1 skip=718 count=1000 of=$T/exp 2>/dev/null
cmp -s $T/got $T/exp || FAIL "the bytes after the write changed"

# A read at the end of the device gives 0 bytes.
n=$(dd if=/dev/md0 bs=512 skip=2048 count=1 2>/dev/null | wc -c)
[ $n -eq 0 ] || FAIL "a read after the end gave $n bytes"

[ $fail -eq 0 ] && echo "ok: raw reads and writes of /dev/md0"
exit $fail
