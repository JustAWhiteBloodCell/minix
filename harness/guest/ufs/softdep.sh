#!/bin/sh
# A mount for writing clears the flag of soft updates.
#
# newfs of FreeBSD turns soft updates on by default (the flag FS_DOSOFTDEP of
# the superblock). The UFS service does not have soft updates: it writes the
# metadata synchronously. It kept the flag, and after a power cut fsck -p
# expected only the damage that soft updates leave. It stopped at the damage
# of synchronous metadata ("UNEXPECTED SOFT UPDATE INCONSISTENCY"), and the
# installed system did not start. The power cut itself is a check of the
# suite (_ufs_disk_power_cut in harness/mxh/suites.py).
. ./lib.sh

disk 16
run newfs /dev/vnd0 || exit 1
dumpfs /dev/vnd0 | grep -q '^flags.*soft-updates' ||
    FAIL "newfs did not turn soft updates on: the check shows nothing"
mnt
dumpfs /dev/vnd0 | grep '^flags.*soft-updates' &&
    FAIL "the mounted file system has the flag of soft updates on the disk"
run touch $M/file
unmount_check
dumpfs /dev/vnd0 | grep '^flags.*soft-updates' &&
    FAIL "the file system has the flag of soft updates after the unmount"
[ $fail -eq 0 ] && echo "ok: the mount clears the flag of soft updates"
exit $fail
