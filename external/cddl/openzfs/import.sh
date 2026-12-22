#!/bin/sh
#
# Copy the files of OpenZFS that MINIX-CS uses from a FreeBSD source tree.
#
# Usage: import.sh FREEBSD_SRC
#
# FREEBSD_SRC is a checkout of the FreeBSD source tree (freebsd-src) at the
# version that sys/external/freebsd/VERSION gives. The script makes dist/
# again. The files in dist/ have no changes for MINIX-CS.
#
# These parts of OpenZFS are not in dist/:
#
#   module/os/linux, include/os/linux, lib/*/os/linux, cmd/*/os/linux
#		The code for the Linux kernel. module/os/linux/spl has the
#		GPL. The exception is the files of LINUX_FILES: they have the
#		CDDL, and the user emulation of OpenZFS (libzpool) uses them.
#   include/os/freebsd/spl/sys/{kstat,sunddi}.h
#		These headers have the GPL.
#   module/icp/asm-{aarch64,arm,ppc64}
#		Assembly code for other processors.
#   tests, contrib, config, rpm, scripts, udev, etc
#		The test suite and the build of OpenZFS for other systems.
#   cmd/{zed,zpool_influxdb,zarcsummary,...}
#		Services and scripts for other systems.
set -e

src=$1/sys/contrib/openzfs
dist=$(dirname "$0")/dist
if [ -z "$1" ] || [ ! -f "$src/META" ]; then
	echo "usage: $0 FREEBSD_SRC" >&2
	exit 1
fi

FILES="AUTHORS CODE_OF_CONDUCT.md COPYRIGHT LICENSE META NOTICE README.md
	module include lib
	cmd/raidz_test cmd/zdb cmd/zfs cmd/zinject cmd/zpool cmd/zstream
	cmd/mount_zfs.c cmd/zfs_ids_to_path.c cmd/zgenhostid.c cmd/zhack.c
	cmd/ztest.c man/man1 man/man4 man/man5 man/man7 man/man8"
LINUX_FILES="abd_os.c arc_os.c trace.c vdev_label_os.c zfs_debug.c
	zfs_racct.c zfs_znode_os.c zio_crypt.c"

rm -rf "$dist"
mkdir "$dist"
(cd "$src" && tar -cf - \
    --exclude='os/linux' --exclude='asm-aarch64' --exclude='asm-arm' \
    --exclude='asm-ppc64' --exclude='os/freebsd/spl/sys/kstat.h' \
    --exclude='os/freebsd/spl/sys/sunddi.h' --exclude='Makefile.am' --exclude='Kbuild.in' \
    --exclude='.gitignore' --exclude='*.abi' \
    $FILES) | (cd "$dist" && tar -xf -)
mkdir -p "$dist/module/os/linux/zfs"
for f in $LINUX_FILES; do
	if [ -f "$src/module/os/linux/zfs/$f" ]; then
		cp "$src/module/os/linux/zfs/$f" "$dist/module/os/linux/zfs"
	fi
done

# The configuration that FreeBSD uses.
mkdir "$dist/freebsd"
cp "$1/sys/modules/zfs/zfs_config.h" "$1/sys/modules/zfs/zfs_gitrev.h" \
    "$dist/freebsd"

# A file that has only the GPL must not come in. "BSD-3-Clause OR GPL-2.0-only"
# gives a choice.
gpl=$(grep -rE 'SPDX-License-Identifier: *L?GPL' "$dist" || true)
if [ -n "$gpl" ]; then
	echo "$0: these files have the GPL:" >&2
	echo "$gpl" >&2
	exit 1
fi
