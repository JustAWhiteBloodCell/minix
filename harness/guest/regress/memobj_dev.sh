#!/bin/sh
# Start the test driver memobj_drv on /dev/mobjtest (major 63), run the
# checks of memobj_dev.c, and stop the driver.
set -e
cc -static -fno-builtin -D_MINIX_SYSTEM=1 -o memobj_drv memobj_drv.c \
	-nodefaultlibs -lchardriver -lsys -lminc
cc -o memobj_dev memobj_dev.c
rm -f /dev/mobjtest /dev/mobjclone
mknod /dev/mobjtest c 63 0
mknod /dev/mobjclone c 63 1
minix-service up "$PWD/memobj_drv" -dev /dev/mobjtest -config "$PWD/memobj_drv.conf"
r=0
./memobj_dev || r=1
minix-service down memobj_drv
rm -f /dev/mobjtest /dev/mobjclone
exit $r
