#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <sys/inotify.h>

#include <errno.h>
#include <fcntl.h>
#include <string.h>

/*
 * inotify(7). VFS keeps the inotify descriptors and their watches; read(2)
 * gives the events. inotify_add_watch_at() with a directory descriptor goes
 * to VFS in a VFS_AT request, as the other *at calls do (see at.c).
 */

int
inotify_init1(int flags)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_inotify.op = INOTIFY_INIT;
	m.m_lc_vfs_inotify.flags = flags;
	return _syscall(VFS_PROC_NR, VFS_INOTIFY, &m);
}

int
inotify_init(void)
{

	return inotify_init1(0);
}

int
inotify_add_watch_at(int fd, int dfd, const char *path, uint32_t mask)
{
	message m, am;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_inotify.op = INOTIFY_ADD_WATCH;
	m.m_lc_vfs_inotify.fd = fd;
	m.m_lc_vfs_inotify.mask = mask;
	m.m_lc_vfs_inotify.name = (vir_bytes)path;
	m.m_lc_vfs_inotify.len = strlen(path) + 1;
	if (dfd == AT_FDCWD || path[0] == '/')
		return _syscall(VFS_PROC_NR, VFS_INOTIFY, &m);

	memset(&am, 0, sizeof(am));
	am.m_lc_vfs_at.call = VFS_INOTIFY;
	am.m_lc_vfs_at.dirfd1 = dfd;
	am.m_lc_vfs_at.dirfd2 = AT_FDCWD;
	am.m_lc_vfs_at.msg = (vir_bytes)&m;
	return _syscall(VFS_PROC_NR, VFS_AT, &am);
}

int
inotify_add_watch(int fd, const char *path, uint32_t mask)
{

	return inotify_add_watch_at(fd, AT_FDCWD, path, mask);
}

int
inotify_rm_watch(int fd, int wd)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_inotify.op = INOTIFY_RM_WATCH;
	m.m_lc_vfs_inotify.fd = fd;
	m.m_lc_vfs_inotify.wd = wd;
	return _syscall(VFS_PROC_NR, VFS_INOTIFY, &m);
}
