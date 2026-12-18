/*
 * posix_fallocate(2). The MINIX file systems do not allocate blocks before
 * a write, thus the call checks the arguments and returns EOPNOTSUPP. This
 * is also the result on NetBSD for a file system that cannot allocate.
 * A program that gets EOPNOTSUPP can set the size of the file with
 * ftruncate(2) and write the data.
 */
#include <sys/cdefs.h>
#include "namespace.h"

#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

/* namespace.h renames the function to _posix_fallocate. */
#ifdef __weak_alias
__weak_alias(posix_fallocate, _posix_fallocate)
#endif

int
posix_fallocate(int fd, off_t offset, off_t len)
{
	struct stat st;
	int flags;

	if (offset < 0 || len <= 0)
		return EINVAL;
	if (offset + len < offset)
		return EFBIG;
	if ((flags = fcntl(fd, F_GETFL)) == -1 || fstat(fd, &st) == -1)
		return EBADF;
	if ((flags & O_ACCMODE) == O_RDONLY)
		return EBADF;
	if (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode))
		return ESPIPE;
	if (!S_ISREG(st.st_mode))
		return ENODEV;
	return EOPNOTSUPP;
}
