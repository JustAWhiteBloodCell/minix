/*
 * Check the libc calls that libpthread wraps as cancellation points:
 * fdatasync(2), fsync_range(2) and msync(2). Also check rasctl(2), which
 * libpthread calls at start-up: MINIX has no restartable atomic sequences,
 * so the call fails with EOPNOTSUPP. Before these calls were in libc, this
 * program did not link.
 */
#include <sys/mman.h>
#include <sys/ras.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

int
main(void)
{
	char *p;
	int fd;

	fd = open("sync_calls.tmp", O_RDWR | O_CREAT | O_TRUNC, 0644);
	write(fd, "data", 4);
	check("fdatasync writes a file", fdatasync(fd) == 0);
	check("fsync_range writes a file",
	    fsync_range(fd, FDATASYNC, 0, 4) == 0);
	check("fsync_range rejects bad flags",
	    fsync_range(fd, 0, 0, 4) == -1 && errno == EINVAL);
	check("fdatasync rejects a bad descriptor",
	    fdatasync(-1) == -1 && errno == EBADF);
	close(fd);
	unlink("sync_calls.tmp");

	p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE,
	    -1, 0);
	check("msync accepts a mapping", msync(p, 4096, MS_SYNC) == 0);
	check("msync rejects MS_SYNC with MS_ASYNC",
	    msync(p, 4096, MS_SYNC | MS_ASYNC) == -1 && errno == EINVAL);
	check("msync rejects an address that is not page-aligned",
	    msync(p + 1, 100, MS_SYNC) == -1 && errno == EINVAL);

	check("rasctl fails with EOPNOTSUPP",
	    rasctl(p, 16, RAS_INSTALL) == -1 && errno == EOPNOTSUPP);
	return failures != 0;
}
