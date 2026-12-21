#!/bin/sh
# Checks devfs, the device file system on /dev. devfs shows a node only for
# a device that a driver serves: the node of a driver comes when the driver
# starts and goes when it stops. The disks and partitions that exist have
# nodes with their FreeBSD names; other drives have none.
#
# Root cause: without devfs, /dev is a directory of the root file system with
# the ~550 nodes of MAKEDEV, for devices that the computer does not have.
# The mount on a devfs directory failed with ENOSYS: vtreefs had no mount
# points (no fdr_mountpt, and its lookup never set is_mountpt).

fail=0
FAIL() { echo "FAIL: $*"; fail=1; }

D=/root/devfs.mnt
mkdir -p $D
umount $D >/dev/null 2>&1
mount -t devfs none $D || { echo "FAIL: mount -t devfs"; exit 1; }
trap 'umount $D >/dev/null 2>&1; minix-service down hello >/dev/null 2>&1' 0

# Nodes of drivers that run, with the major, minor, mode and owner.
check_node() { # path major minor mode
	[ -c $D/$1 ] || { FAIL "$1 is not a character device"; return; }
	got=`stat -f "%Hr %Lr %Lp" $D/$1`
	[ "$got" = "$2 $3 $4" ] || FAIL "$1: '$got', expected '$2 $3 $4'"
}
check_node null 1 3 666
check_node zero 1 5 666
check_node ttyu1 4 17 660
check_node tty 5 0 666
check_node ptmx 9 0 666

[ "`readlink $D/stdin`" = "fd/0" ] || FAIL "stdin is not a link to fd/0"
[ "`readlink $D/urandom`" = "random" ] || FAIL "urandom is not a link"
[ -c $D/fd/63 ] || FAIL "no fd/63 at lookup"
[ -d $D/pts -a -d $D/shm ] || FAIL "no pts or shm directory"

# The root disk of the node, and its three partitions.
for n in vtbd0 vtbd0s1 vtbd0s2 vtbd0s3; do
	[ -b $D/$n ] || FAIL "no block node $n"
done
[ -e $D/vtbd0s4 ] && FAIL "vtbd0s4 has no size but has a node"

# No nodes of MINIX names, and none of drivers that do not run.
for n in c0d0 c0d0p0 c1d7p3s3 eepromb3s57 ttyp0 hello; do
	[ -e $D/$n ] && FAIL "node $n exists"
done
total=`ls $D | wc -l`
[ $total -lt 80 ] || FAIL "$total nodes in the root directory"

# A driver that starts gets its node; when it stops, the node goes.
minix-service up /service/hello -major 17 || FAIL "cannot start hello"
i=0
while [ ! -c $D/hello -a $i -lt 20 ]; do sleep 1; i=`expr $i + 1`; done
check_node hello 17 0 644
[ "`cat $D/hello 2>/dev/null | head -1`" != "" ] ||
    FAIL "read of hello gives nothing"
minix-service down hello
i=0
while [ -e $D/hello -a $i -lt 20 ]; do sleep 1; i=`expr $i + 1`; done
[ -e $D/hello ] && FAIL "hello node stays after the driver stopped"

# chmod, mknod, ln -s and rm.
chmod 600 $D/null && check_node null 1 3 600
chmod 666 $D/null
mknod $D/mynode c 17 0 && check_node mynode 17 0 644
ln -s null $D/mylink && [ "`readlink $D/mylink`" = "null" ] ||
    FAIL "ln -s"
rm -f $D/mynode $D/mylink
[ -e $D/mynode -o -e $D/mylink ] && FAIL "rm"

# A file system mounts on a directory of devfs (as ptyfs on /dev/pts), and
# the directory is a mount point again after the unmount.
for n in 1 2; do
	mount -t procfs none $D/pts >/dev/null 2>&1 ||
	    { FAIL "mount $n on the pts directory of devfs"; break; }
	[ -f $D/pts/uptime ] || FAIL "mount $n: no procfs files"
	umount $D/pts >/dev/null 2>&1 || FAIL "umount $n"
done

[ $fail = 0 ] && echo "devfs: all checks pass"
exit $fail
