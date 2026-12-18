/*
 * posix_fallocate(2) is in libc. It checks its arguments as POSIX tells,
 * and for a regular file it returns EOPNOTSUPP: the MINIX file systems do
 * not allocate blocks before a write. LLVM uses the call, and it uses
 * ftruncate(2) when the result is EOPNOTSUPP.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

static int fail;

static void
check(int got, int want, const char *what)
{
	if (got != want) {
		printf("FAIL: %s: %d, expected %d\n", what, got, want);
		fail = 1;
	}
}

int
main(void)
{
	const char *path = "/tmp/posix_fallocate.tmp";
	int fd, rfd, p[2];

	fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	rfd = open(path, O_RDONLY);
	if (fd < 0 || rfd < 0 || pipe(p) != 0) {
		perror("setup");
		return 1;
	}
	check(posix_fallocate(fd, 0, 4096), EOPNOTSUPP, "regular file");
	check(posix_fallocate(fd, -1, 4096), EINVAL, "negative offset");
	check(posix_fallocate(fd, 0, 0), EINVAL, "zero length");
	check(posix_fallocate(rfd, 0, 4096), EBADF, "file open for read only");
	check(posix_fallocate(-1, 0, 4096), EBADF, "bad descriptor");
	check(posix_fallocate(p[1], 0, 4096), ESPIPE, "pipe");
	unlink(path);
	return fail;
}
