/*
 * The ioctl of /dev/zfs. The ZFS service has the interface of OpenZFS, and
 * not the older interface of FreeBSD.
 */
#include <sys/ioctl.h>
#include <sys/zfs_ioctl.h>

#include <errno.h>

#include <os/freebsd/zfs/sys/zfs_ioctl_compat.h>

#include "libzfs_core_impl.h"

int
lzc_ioctl_fd_os(int fd, unsigned long request, zfs_cmd_t *zc)
{
	zfs_iocparm_t zp;
	size_t size = zc->zc_nvlist_dst_size;

	zp.zfs_ioctl_version = ZFS_IOCVER_OZFS;
	zp.zfs_cmd = (uint64_t)(uintptr_t)zc;
	zp.zfs_cmd_size = sizeof (*zc);
	if (ioctl(fd, _IOWR('Z', request, zfs_iocparm_t), &zp) != 0)
		return (-1);
	/* The list did not fit in the buffer. */
	if (zc->zc_nvlist_dst_size > size) {
		errno = ENOMEM;
		return (-1);
	}
	return (0);
}
