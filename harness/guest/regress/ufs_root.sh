#!/bin/sh
# The file systems of the disk image (/, /usr and /home) are UFS2 that the
# UFS code of FreeBSD accepts: the boot RAM disk mounts the root file system
# with the ufs service.
#
# Root cause of the issue: makefs (the host tool that makes the file systems
# of the image) put the superblock of UFS2 at byte 8192, the place of UFS1.
# The UFS code of FreeBSD accepts the superblock of UFS2 only at byte 65536
# (SBLOCK_UFS2), thus fsck_ffs and the ufs service refused the file systems.
# Also, makefs -Z with an offset cut the image file to the size of the new
# file system, and removed the file systems before it in the image. And
# makefs made only the inodes of the files: the file systems had no free
# inodes, and the creation of a file failed with ENOSPC.

fail=0

FAIL()
{
	echo "FAIL: $*"
	fail=1
}

for dir in / /usr /home; do
	line=$(mount | awk -v d=$dir '$3 == d { print $1, $5 }')
	set -- $line
	dev=$1
	type=$2
	if [ "$type" != ufs ]; then
		FAIL "$dir is on '$type', not on ufs"
		continue
	fi
	loc=$(dumpfs $dev 2>/dev/null | awk '/^superblock location/ { print $3; exit }')
	magic=$(dumpfs $dev 2>/dev/null | awk '/^magic/ { print $3; exit }')
	[ "$loc" = 65536 ] ||
	    FAIL "$dir ($dev): the superblock is at '$loc', not at 65536"
	[ "$magic" = "(UFS2)" ] || FAIL "$dir ($dev): '$magic', not UFS2"
	[ -n "$loc" ] && echo "ok: $dir is UFS2 on $dev, superblock at $loc"
	ifree=$(dumpfs $dev 2>/dev/null |
	    awk '{ for (i = 1; i < NF; i++) if ($i == "nifree") { print $(i + 1); exit } }')
	[ "${ifree:-0}" -ge 1000 ] ||
	    FAIL "$dir ($dev): only '$ifree' free inodes"
done

# The file systems are writable (a UFS file system that is not clean is
# mounted read-only).
for dir in /tmp /usr/tmp /home; do
	f=$dir/ufs_root.$$
	if echo data >$f && [ "$(cat $f)" = data ]; then
		echo "ok: $dir is writable"
	else
		FAIL "cannot write $f"
	fi
	rm -f $f
done

exit $fail
