#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <errno.h>
#include <string.h>
#include <unistd.h>

/*
 * fdatasync(2) and fsync_range(2). The file systems of MINIX write all data
 * and metadata of a file on VFS_FSYNC: this does more than these calls must
 * do.
 */
int _sys_fdatasync(int);
int _sys_fsync_range(int, int, off_t, off_t);

#ifdef __weak_alias
__weak_alias(fdatasync, _sys_fdatasync)
__weak_alias(_fdatasync, _sys_fdatasync)
__weak_alias(fsync_range, _sys_fsync_range)
__weak_alias(_fsync_range, _sys_fsync_range)
#endif

static int
vfs_fsync(int fd)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_fsync.fd = fd;

	return _syscall(VFS_PROC_NR, VFS_FSYNC, &m);
}

int
_sys_fdatasync(int fd)
{

	return vfs_fsync(fd);
}

int
_sys_fsync_range(int fd, int how, off_t start, off_t length)
{

	if ((how & (FDATASYNC | FFILESYNC)) == 0 ||
	    (how & ~(FDATASYNC | FFILESYNC | FDISKSYNC)) != 0 ||
	    start < 0 || length < 0) {
		errno = EINVAL;
		return -1;
	}
	return vfs_fsync(fd);
}
