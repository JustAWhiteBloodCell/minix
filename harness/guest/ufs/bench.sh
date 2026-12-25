#!/bin/sh
# Time file operations on MFS, UFS or ZFS on an empty disk: sh bench.sh
# mfs|ufs|zfs DISK. The disk is overwritten. cc.c in the current directory
# is the C file for the compile test. docs/ufs.md has results.
fs=$1; d=$2; m=/mnt/b
mkdir -p $m
t() { /usr/bin/time -p sh -c "$1" 2>&1 >/dev/null | awk '/real/{print $2}'; }
mk() {
  case $fs in
  ufs) newfs $d >/dev/null && mount -t ufs $d $m ;;
  mfs) mkfs.mfs $d >/dev/null && mount -t mfs $d $m ;;
  zfs) zpool create -f -O compression=off -m $m b $d ;;
  esac
}
um() { case $fs in zfs) zpool export b ;; *) umount $m ;; esac; }
re() { case $fs in zfs) zpool export b; zpool import -d $d b ;; *) umount $m; mount -t $fs $d $m ;; esac; }
mk || exit 1
echo "$fs write256M $(t "dd if=/dev/zero of=$m/big bs=64k count=4096 && sync")"
re
echo "$fs read256M $(t "dd if=$m/big of=/dev/null bs=64k")"
echo "$fs write8k32M $(t "dd if=/dev/zero of=$m/small bs=8k count=4096 && sync")"
rm -f $m/big $m/small; sync
echo "$fs create2000 $(t "mkdir $m/c && cd $m/c && i=0; while [ \$i -lt 2000 ]; do : > f\$i; i=\$((i+1)); done; sync")"
echo "$fs rm2000 $(t "rm -rf $m/c; sync")"
echo "$fs cpinclude $(t "cp -R /usr/include $m/inc && sync")"
re
echo "$fs findinclude $(t "find $m/inc -type f | wc -l")"
echo "$fs rminclude $(t "rm -rf $m/inc; sync")"
mkdir -p $m/cc && cp $PWD/cc.c $m/cc/ 2>/dev/null
echo "$fs cc20 $(t "cd $m/cc && i=0; while [ \$i -lt 20 ]; do cc -c -o o\$i.o cc.c; i=\$((i+1)); done")"
um
