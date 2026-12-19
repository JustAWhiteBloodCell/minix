/*
 * The *at system calls: openat(2), fstatat(2), faccessat(2), mkdirat(2),
 * mknodat(2), mkfifoat(2), unlinkat(2), readlinkat(2), fchmodat(2),
 * fchownat(2), symlinkat(2), linkat(2), renameat(2) and utimensat(2).
 *
 * Each call makes the request message of its path call (VFS_OPEN,
 * VFS_STAT, ...). A relative path with a directory file descriptor goes to
 * VFS in a VFS_AT request: VFS then starts the lookup of the path in that
 * directory. Other requests go to VFS without a change.
 */
#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>

/*
 * Give the directory file descriptor for a path: AT_FDCWD for an absolute
 * path, because VFS does not use the descriptor then.
 */
static int
at_dirfd(int fd, const char *path)
{

	return (path[0] == '/') ? AT_FDCWD : fd;
}

/*
 * Send the request 'm' of the path call 'call'. The first path of the call
 * starts in 'fd1', the second path (of VFS_LINK and VFS_RENAME) in 'fd2'.
 */
static int
at_syscall(int call, message *m, int fd1, int fd2, int flags)
{
	message am;

	if (fd1 == AT_FDCWD && fd2 == AT_FDCWD && flags == 0 &&
	    call != VFS_LINK)
		return _syscall(VFS_PROC_NR, call, m);

	memset(&am, 0, sizeof(am));
	am.m_lc_vfs_at.call = call;
	am.m_lc_vfs_at.dirfd1 = fd1;
	am.m_lc_vfs_at.dirfd2 = fd2;
	am.m_lc_vfs_at.flags = flags;
	am.m_lc_vfs_at.msg = (vir_bytes)m;
	return _syscall(VFS_PROC_NR, VFS_AT, &am);
}

int
openat(int fd, const char *path, int flags, ...)
{
	message m;
	va_list ap;
	int call;

	memset(&m, 0, sizeof(m));
	if (flags & O_CREAT) {
		va_start(ap, flags);
		m.m_lc_vfs_creat.mode = va_arg(ap, mode_t);
		va_end(ap);
		m.m_lc_vfs_creat.len = strlen(path) + 1;
		m.m_lc_vfs_creat.flags = flags;
		m.m_lc_vfs_creat.name = (vir_bytes)path;
		call = VFS_CREAT;
	} else {
		_loadname(path, &m);
		m.m_lc_vfs_path.flags = flags;
		call = VFS_OPEN;
	}
	return at_syscall(call, &m, at_dirfd(fd, path), AT_FDCWD, 0);
}

int
fstatat(int fd, const char *path, struct stat *st, int flags)
{
	message m;

	if ((flags & ~AT_SYMLINK_NOFOLLOW) != 0) {
		errno = EINVAL;
		return -1;
	}
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_stat.len = strlen(path) + 1;
	m.m_lc_vfs_stat.name = (vir_bytes)path;
	m.m_lc_vfs_stat.buf = (vir_bytes)st;
	return at_syscall((flags & AT_SYMLINK_NOFOLLOW) ? VFS_LSTAT : VFS_STAT,
	    &m, at_dirfd(fd, path), AT_FDCWD, 0);
}

int
faccessat(int fd, const char *path, int mode, int flags)
{
	message m;

	if ((flags & ~AT_EACCESS) != 0) {
		errno = EINVAL;
		return -1;
	}
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_path.mode = mode;
	_loadname(path, &m);
	return at_syscall(VFS_ACCESS, &m, at_dirfd(fd, path), AT_FDCWD,
	    flags);
}

int
mkdirat(int fd, const char *path, mode_t mode)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_path.mode = mode;
	_loadname(path, &m);
	return at_syscall(VFS_MKDIR, &m, at_dirfd(fd, path), AT_FDCWD, 0);
}

int
mknodat(int fd, const char *path, mode_t mode, dev_t dev)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_mknod.len = strlen(path) + 1;
	m.m_lc_vfs_mknod.mode = mode;
	m.m_lc_vfs_mknod.device = dev;
	m.m_lc_vfs_mknod.name = (vir_bytes)path;
	return at_syscall(VFS_MKNOD, &m, at_dirfd(fd, path), AT_FDCWD, 0);
}

int
mkfifoat(int fd, const char *path, mode_t mode)
{

	return mknodat(fd, path, S_IFIFO | (mode & ALLPERMS), 0);
}

int
unlinkat(int fd, const char *path, int flags)
{
	message m;

	if ((flags & ~AT_REMOVEDIR) != 0) {
		errno = EINVAL;
		return -1;
	}
	memset(&m, 0, sizeof(m));
	_loadname(path, &m);
	return at_syscall((flags & AT_REMOVEDIR) ? VFS_RMDIR : VFS_UNLINK,
	    &m, at_dirfd(fd, path), AT_FDCWD, 0);
}

ssize_t
readlinkat(int fd, const char *path, char *buf, size_t bufsize)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readlink.namelen = strlen(path) + 1;
	m.m_lc_vfs_readlink.bufsize = bufsize;
	m.m_lc_vfs_readlink.name = (vir_bytes)path;
	m.m_lc_vfs_readlink.buf = (vir_bytes)buf;
	return at_syscall(VFS_READLINK, &m, at_dirfd(fd, path), AT_FDCWD,
	    0);
}

/*
 * The MINIX file systems keep no mode and no owner for a symbolic link.
 * Thus fchmodat(2) and fchownat(2) with AT_SYMLINK_NOFOLLOW change a file
 * that is not a symbolic link, and give EOPNOTSUPP for a symbolic link.
 */
static int
at_nofollow_check(int fd, const char *path, int flags)
{
	struct stat st;

	if ((flags & ~AT_SYMLINK_NOFOLLOW) != 0) {
		errno = EINVAL;
		return -1;
	}
	if (flags & AT_SYMLINK_NOFOLLOW) {
		if (fstatat(fd, path, &st, AT_SYMLINK_NOFOLLOW) == -1)
			return -1;
		if (S_ISLNK(st.st_mode)) {
			errno = EOPNOTSUPP;
			return -1;
		}
	}
	return 0;
}

int
fchmodat(int fd, const char *path, mode_t mode, int flags)
{
	message m;

	if (at_nofollow_check(fd, path, flags) == -1)
		return -1;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_path.mode = mode;
	_loadname(path, &m);
	return at_syscall(VFS_CHMOD, &m, at_dirfd(fd, path), AT_FDCWD, 0);
}

int
fchownat(int fd, const char *path, uid_t owner, gid_t group, int flags)
{
	message m;

	if (at_nofollow_check(fd, path, flags) == -1)
		return -1;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_chown.len = strlen(path) + 1;
	m.m_lc_vfs_chown.owner = owner;
	m.m_lc_vfs_chown.group = group;
	m.m_lc_vfs_chown.name = (vir_bytes)path;
	return at_syscall(VFS_CHOWN, &m, at_dirfd(fd, path), AT_FDCWD, 0);
}

int
symlinkat(const char *target, int fd, const char *path)
{
	message m;

	/* VFS looks up only the path of the new link. */
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_link.len1 = strlen(target) + 1;
	m.m_lc_vfs_link.len2 = strlen(path) + 1;
	m.m_lc_vfs_link.name1 = (vir_bytes)target;
	m.m_lc_vfs_link.name2 = (vir_bytes)path;
	return at_syscall(VFS_SYMLINK, &m, at_dirfd(fd, path), AT_FDCWD, 0);
}

int
linkat(int fd1, const char *path1, int fd2, const char *path2, int flags)
{
	message m;

	if ((flags & ~AT_SYMLINK_FOLLOW) != 0) {
		errno = EINVAL;
		return -1;
	}
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_link.len1 = strlen(path1) + 1;
	m.m_lc_vfs_link.len2 = strlen(path2) + 1;
	m.m_lc_vfs_link.name1 = (vir_bytes)path1;
	m.m_lc_vfs_link.name2 = (vir_bytes)path2;
	return at_syscall(VFS_LINK, &m, at_dirfd(fd1, path1),
	    at_dirfd(fd2, path2), flags);
}

int
renameat(int fd1, const char *path1, int fd2, const char *path2)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_link.len1 = strlen(path1) + 1;
	m.m_lc_vfs_link.len2 = strlen(path2) + 1;
	m.m_lc_vfs_link.name1 = (vir_bytes)path1;
	m.m_lc_vfs_link.name2 = (vir_bytes)path2;
	return at_syscall(VFS_RENAME, &m, at_dirfd(fd1, path1),
	    at_dirfd(fd2, path2), 0);
}

int
utimensat(int fd, const char *path, const struct timespec tv[2], int flags)
{
	static const struct timespec now[2] = {
		{ 0, UTIME_NOW }, { 0, UTIME_NOW }
	};
	message m;

	if (tv == NULL)
		tv = now;
	if (path == NULL) {
		errno = EINVAL;
		return -1;
	}
	if (path[0] == '\0') {
		errno = ENOENT;
		return -1;
	}
	if ((flags & ~AT_SYMLINK_NOFOLLOW) != 0) {
		errno = EINVAL;
		return -1;
	}
	memset(&m, 0, sizeof(m));
	m.m_vfs_utimens.len = strlen(path) + 1;
	m.m_vfs_utimens.name = __UNCONST(path);
	m.m_vfs_utimens.atime = tv[0].tv_sec;
	m.m_vfs_utimens.mtime = tv[1].tv_sec;
	m.m_vfs_utimens.ansec = tv[0].tv_nsec;
	m.m_vfs_utimens.mnsec = tv[1].tv_nsec;
	m.m_vfs_utimens.flags = flags;
	return at_syscall(VFS_UTIMENS, &m, at_dirfd(fd, path), AT_FDCWD, 0);
}
