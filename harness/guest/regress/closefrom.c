/*
 * closefrom(3) closes all file descriptors from a number up.
 *
 * Root cause of the check: closefrom returned -1 with EBADF if no
 * descriptor in the range was open. NetBSD returns 0 then, and gives
 * EBADF only for a negative number. ssh calls closefrom(3) when only
 * standard input, output and error are open, and it stopped with
 * "closefrom failed: Bad file descriptor".
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d: %s)\n", what, errno, strerror(errno));
	failures++;
}

int
main(void)
{
	int fd;

	/* Nothing is open from 20 up. */
	if (closefrom(20) != 0)
		fail("closefrom with no open descriptor in the range");

	/* Open descriptors close. */
	if ((fd = open("/dev/null", O_RDONLY)) < 0 || dup2(fd, 25) != 25)
		fail("open or dup2");
	if (closefrom(fd) != 0)
		fail("closefrom with open descriptors");
	if (fcntl(fd, F_GETFD) != -1 || errno != EBADF ||
	    fcntl(25, F_GETFD) != -1 || errno != EBADF)
		fail("a descriptor in the range is still open");
	if (fcntl(STDERR_FILENO, F_GETFD) == -1)
		fail("standard error is closed");

	errno = 0;
	if (closefrom(-1) != -1 || errno != EBADF)
		fail("closefrom(-1) does not fail with EBADF");

	return failures != 0;
}
