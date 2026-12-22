# The functions of the UFS checks. A check reads this file with ".".
#
# The disk is a vnd disk. Its image is not on the root file system: VFS sends
# the block I/O of a device that is not mounted to the root file system, which
# then waits for vnd, while vnd waits for the root file system to read the
# image.

D=/usr/tmp/ufs.dir
M=$D/mnt
fail=0
FAIL() { echo "FAIL: $*"; fail=1; }

cleanup() {
	umount $M >/dev/null 2>&1
	vndconfig -u vnd0 >/dev/null 2>&1
	rm -rf $D
}

# Make a disk of $1 MB as /dev/vnd0.
disk() {
	cleanup
	trap cleanup 0
	mkdir -p $M || exit 1
	dd if=/dev/zero of=$D/img bs=1048576 count=1 seek=`expr $1 - 1` \
	    2>/dev/null || exit 1
	vndconfig vnd0 $D/img || { FAIL "vndconfig"; exit 1; }
}

# Run a command; its output is of interest only if it fails.
run() {
	"$@" >$D/out 2>&1 || { FAIL "$*: status $?"; cat $D/out; return 1; }
}

# Mount the disk with the options $*.
mnt() {
	run mount -t ufs "$@" /dev/vnd0 $M || exit 1
}

# fsck_ffs must find nothing to repair. Its status does not tell that: with -n
# it is 0. It writes a line in capitals for each error.
clean() {
	fsck_ffs -n -f /dev/vnd0 >$D/fsck 2>&1
	st=$?
	[ $st -eq 0 ] && ! grep -E 'UNREF|WRONG|BAD|INCORRECT|DUP|MISSING|SALVAGE|UNALLOCATED|WERE MODIFIED|MARKED DIRTY|alternate superblock' \
	    $D/fsck >/dev/null
}

check_clean() {
	clean || { FAIL "fsck_ffs $1: status $st"; cat $D/fsck; }
}

# Unmount the disk and check it.
unmount_check() {
	run umount $M || exit 1
	check_clean "after the unmount"
}
