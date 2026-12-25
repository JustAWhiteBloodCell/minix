#include "syslib.h"

#include <string.h>

int
copyfd(endpoint_t endpt, int fd, int what)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vfs_copyfd.endpt = endpt;
	m.m_lsys_vfs_copyfd.fd = fd;
	m.m_lsys_vfs_copyfd.what = what;

	return _taskcall(VFS_PROC_NR, VFS_COPYFD, &m);
}

/*
 * COPYFD_NEWCDEV with the size of the file: lseek(2) with SEEK_END gives
 * 'size'. A dma-buf has a fixed size, and programs get it with lseek.
 * 'flags' can be COPYFD_CLOEXEC.
 */
int
copyfd_newcdev(endpoint_t endpt, int minor, int flags, off_t size)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vfs_copyfd.endpt = endpt;
	m.m_lsys_vfs_copyfd.fd = minor;
	m.m_lsys_vfs_copyfd.what = COPYFD_NEWCDEV | flags;
	m.m_lsys_vfs_copyfd.size = size;

	return _taskcall(VFS_PROC_NR, VFS_COPYFD, &m);
}
