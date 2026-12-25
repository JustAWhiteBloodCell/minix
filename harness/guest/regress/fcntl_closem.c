/*
 * fcntl(F_CLOSEM) and closefrom(3) close all descriptors from the given one,
 * also if that descriptor is not open. fcntl(F_MAXFD) gives the highest
 * open descriptor.
 *
 * Root cause: <fcntl.h> defines F_CLOSEM and F_MAXFD (NetBSD), but VFS did
 * not know them and gave EINVAL, and libc had no closefrom(). GLib takes
 * F_CLOSEM when the header defines it: g_spawn() and GSubprocess then
 * failed with "Failed to close file descriptor for child process (Invalid
 * argument)".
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
	printf("FAIL: %s (%s)\n", what, strerror(errno));
	failures++;
}

int
main(void)
{
	int fd[4], i;

	/* Descriptors 3 to 6 are open, then a hole at 7, then 8. */
	for (i = 0; i < 4; i++)
		if ((fd[i] = open("/dev/null", O_RDONLY)) < 0)
			fail("open /dev/null");
	if (dup2(fd[0], 8) != 8)
		fail("dup2 to 8");
	errno = 0;
	if (fcntl(0, F_MAXFD) != 8)
		fail("F_MAXFD does not give 8");

	/* From the hole: 8 is closed, 3 to 6 stay open. */
	if (fcntl(7, F_CLOSEM) != 0)
		fail("F_CLOSEM from a descriptor that is not open");
	errno = 0;
	if (fcntl(8, F_GETFD) != -1 || errno != EBADF)
		fail("F_CLOSEM did not close descriptor 8");
	for (i = 0; i < 4; i++)
		if (fcntl(fd[i], F_GETFD) == -1)
			fail("F_CLOSEM closed a descriptor below the first");

	/* closefrom(5): 5 and 6 are closed, 3 and 4 stay open. */
	if (closefrom(fd[2]) != 0)
		fail("closefrom");
	errno = 0;
	if (fcntl(fd[2], F_GETFD) != -1 || fcntl(fd[3], F_GETFD) != -1)
		fail("closefrom did not close the descriptors from the first");
	if (fcntl(fd[0], F_GETFD) == -1 || fcntl(fd[1], F_GETFD) == -1)
		fail("closefrom closed a descriptor below the first");
	errno = 0;
	if (fcntl(0, F_MAXFD) != fd[1])
		fail("F_MAXFD does not give the highest open descriptor");

	errno = 0;
	if (fcntl(-1, F_CLOSEM) != -1 || errno != EBADF)
		fail("F_CLOSEM of -1 does not give EBADF");

	printf("%d failures\n", failures);
	return failures != 0;
}
