/*
 * fchmodat(2), for the cases that VFS can do: AT_FDCWD or an absolute
 * path. VFS cannot look up a path relative to an open directory, thus a
 * relative path with an other descriptor gives EINVAL, as utimensat(2)
 * does. With AT_SYMLINK_NOFOLLOW the call changes the mode of a file that
 * is not a symbolic link; for a symbolic link it gives EOPNOTSUPP, because
 * the MINIX file systems do not keep a mode for symbolic links.
 */
#include <sys/cdefs.h>
#include "namespace.h"

#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>

int
fchmodat(int fd, const char *path, mode_t mode, int flags)
{
	struct stat st;

	if (path == NULL) {
		errno = EFAULT;
		return -1;
	}
	if ((flags & ~AT_SYMLINK_NOFOLLOW) != 0) {
		errno = EINVAL;
		return -1;
	}
	if (fd != AT_FDCWD && path[0] != '/') {
		errno = EINVAL;
		return -1;
	}
	if (flags & AT_SYMLINK_NOFOLLOW) {
		if (lstat(path, &st) == -1)
			return -1;
		if (S_ISLNK(st.st_mode)) {
			errno = EOPNOTSUPP;
			return -1;
		}
	}
	return chmod(path, mode);
}
