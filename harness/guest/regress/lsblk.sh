#!/bin/sh
# Checks lsblk(8): the tree of the disks and partitions of devfs, the sizes,
# the types, the MINIX names, the partition types, the file systems, their
# labels and UUIDs, the mount points, ZFS pool members, GUID partition
# tables and the JSON output.
#
# lsblk must find the mount point of a device from the device number of the
# mounted file system (st_dev): a mount can have a name that is not a node of
# devfs, for example a MINIX name.
#
# A vnd disk gets an MBR with three slices, MINIX sub-partitions in slice
# 2, and an MFS file system in slice 1. The image of the vnd disk is not on
# the root file system: VFS sends the block I/O of a device that is not
# mounted to the root file system, which then waits for vnd, while vnd
# waits for the root file system to read the image.

LSBLK=${LSBLK:-lsblk}
D=/usr/tmp/lsblk.dir
fail=0
FAIL() { echo "FAIL: $*"; fail=1; }

cleanup() {
	umount $D/mnt >/dev/null 2>&1
	zpool destroy -f lsblkpool >/dev/null 2>&1
	vndconfig -u vnd0 >/dev/null 2>&1
	vndconfig -u vnd1 >/dev/null 2>&1
	rm -rf $D
}
cleanup
trap cleanup 0
mkdir -p $D/mnt || exit 1

# The root disk of the node: the slices of root, /usr and /home.
got=`$LSBLK -l -n -o NAME,TYPE,MINIX,PARTTYPE,FSTYPE,MOUNTPOINT /dev/vtbd0`
exp="vtbd0   disk c0d0
vtbd0s1 part c0d0p0 0xa5 ufs /
vtbd0s2 part c0d0p1 0xa5 ufs /usr
vtbd0s3 part c0d0p2 0xa5 ufs /home"
[ "$got" = "$exp" ] || FAIL "root disk:
$got
expected:
$exp"

# The size in bytes is the size that DIOCGETP gives (devsize: sectors).
for n in vtbd0 vtbd0s2; do
	got=`$LSBLK -b -d -n -o SIZE /dev/$n`
	exp=`expr \`devsize /dev/$n\` \* 512`
	[ "$got" = "$exp" ] || FAIL "size of $n: '$got', expected '$exp'"
done

# The free space of a mounted file system is the free space of statvfs.
got=`$LSBLK -b -n -o FSAVAIL /dev/vtbd0s3`
exp=`df -k /home | awk 'NR == 2 { print $4 * 1024 }'`
[ "$got" = "$exp" ] || FAIL "FSAVAIL of /home: '$got', expected '$exp'"

# A vnd disk with slices, sub-partitions and a mounted file system.
dd if=/dev/zero of=$D/img bs=1024 count=8192 2>/dev/null || exit 1
vndconfig vnd0 $D/img || { FAIL "vndconfig"; exit 1; }
partition -mf /dev/vnd0 8 81:4096 81:2048 83:1+ >/dev/null ||
    FAIL "partition vnd0"
# A lookup of a new partition makes devfs probe the disk again.
ls /dev/vnd0s1 /dev/vnd0s2 /dev/vnd0s3 >/dev/null || FAIL "no vnd0 slices"
partition -f /dev/vnd0s2 81:1024 81:1+ >/dev/null || FAIL "partition vnd0s2"
ls /dev/vnd0s2a /dev/vnd0s2b >/dev/null || FAIL "no vnd0s2 sub-partitions"
mkfs.mfs /dev/vnd0s1 >/dev/null 2>&1 || FAIL "mkfs vnd0s1"
mount -t mfs /dev/vnd0s1 $D/mnt >/dev/null || FAIL "mount vnd0s1"

got=`$LSBLK -i -o NAME,TYPE,PARTTYPE,START,FSTYPE,PTTYPE,MOUNTPOINT /dev/vnd0`
# partition(8) puts the sub-partitions after the sector of their table.
exp="NAME        TYPE PARTTYPE START FSTYPE PTTYPE MOUNTPOINT
vnd0        vnd                        dos
|-vnd0s1    part 0x81         8 mfs           $D/mnt
|-vnd0s2    part 0x81      4104        dos
| |-vnd0s2a part 0x81      4105
| \`-vnd0s2b part 0x81      5129
\`-vnd0s3    part 0x83      6152"
[ "$got" = "$exp" ] || FAIL "vnd0 tree:
$got
expected:
$exp"

got=`$LSBLK -b -l -n -o NAME,SIZE,PKNAME /dev/vnd0`
exp="vnd0    8388608
vnd0s1  2097152 vnd0
vnd0s2  1048576 vnd0
vnd0s2a  524288 vnd0s2
vnd0s2b  523776 vnd0s2
vnd0s3  5238784 vnd0"
[ "$got" = "$exp" ] || FAIL "vnd0 sizes:
$got
expected:
$exp"

# The tree of all devices has the root disk and the vnd disk; -d gives
# only the disks; -P gives pairs for scripts.
$LSBLK | grep -q '^vtbd0 ' || FAIL "lsblk has no vtbd0"
$LSBLK | grep -q "vnd0s1 .*part $D/mnt\$" || FAIL "lsblk has no vnd0s1"
[ "`$LSBLK -d -n -o NAME | grep -c s`" = 0 ] || FAIL "-d lists partitions"
got=`$LSBLK -P -o NAME,FSTYPE,MOUNTPOINT /dev/vnd0s1`
[ "$got" = "NAME=\"vnd0s1\" FSTYPE=\"mfs\" MOUNTPOINT=\"$D/mnt\"" ] ||
    FAIL "-P: '$got'"

# The UTF-8 tree uses the box drawing characters.
LC_ALL=en_US.UTF-8 $LSBLK -n -o NAME /dev/vnd0 | grep -q "$(printf '\342\224\224\342\224\200vnd0s3')" ||
    FAIL "no UTF-8 tree"

# The UUID of a UFS2 file system is fs_id of its super block.
$LSBLK -n -o UUID /dev/vtbd0s1 | grep -Eq '^[0-9a-f]{16}$' ||
    FAIL "no UUID for the UFS file system of vtbd0s1"

# JSON: the partitions are in "children" of their disk; null for no value.
got=`$LSBLK -J -o NAME,FSTYPE /dev/vnd0`
echo "$got" | grep -q '"blockdevices": \[' || FAIL "-J: no blockdevices"
echo "$got" | grep -q '"children": \[' || FAIL "-J: no children"
echo "$got" | grep -q '{"name": "vnd0s1", "fstype": "mfs"}' ||
    FAIL "-J: no vnd0s1 with fstype mfs"
echo "$got" | grep -q '{"name": "vnd0s3", "fstype": null}' ||
    FAIL "-J: no null fstype for vnd0s3"
[ "`$LSBLK -J -l -o NAME /dev/vnd0 | grep -c '"name"'`" = 6 ] ||
    FAIL "-J -l does not list the six devices of vnd0"

# A protective MBR (type 0xee) is a GUID partition table.
umount $D/mnt >/dev/null 2>&1
partition -mf /dev/vnd0 8 ee:1+ >/dev/null || FAIL "partition vnd0 ee"
got=`$LSBLK -d -n -o PTTYPE /dev/vnd0`
[ "$got" = gpt ] || FAIL "PTTYPE of a protective MBR: '$got', expected gpt"

# A ZFS pool member has the pool name as its label and the pool GUID as its
# UUID, from the nvlist of the vdev label.
dd if=/dev/zero of=$D/zimg bs=1m count=1 seek=95 2>/dev/null || exit 1
if vndconfig vnd1 $D/zimg && zpool create -f lsblkpool /dev/vnd1 >/dev/null
then
	guid=`zpool get -H -o value guid lsblkpool`
	got=`$LSBLK -d -n -o NAME,FSTYPE,LABEL,UUID /dev/vnd1`
	exp="vnd1 zfs_member lsblkpool $guid"
	[ "$got" = "$exp" ] || FAIL "ZFS member:
$got
expected:
$exp"
	zpool destroy -f lsblkpool
else
	FAIL "zpool create on vnd1"
fi

[ $fail = 0 ] && echo "lsblk: OK"
exit $fail
