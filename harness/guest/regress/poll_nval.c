/*
 * poll(2) and ppoll(2) with a descriptor that is not open: the call sets
 * POLLNVAL for that descriptor, examines the other descriptors, and
 * returns at once. A negative descriptor is ignored.
 *
 * Root cause of the check: libc makes poll with select(2), and select
 * fails with EBADF if a descriptor is not open. poll then also failed
 * with EBADF. The ssh client stopped with "poll: Bad file descriptor".
 */
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d: %s)\n", what, errno, strerror(errno));
	failures++;
}

static void
check(const char *what, int r, struct pollfd *pfd)
{
	if (r != 2)
		fail(what);
	else if (pfd[0].revents != POLLNVAL || pfd[1].revents != 0 ||
	    pfd[2].revents != POLLIN) {
		printf("FAIL: %s: revents 0x%x 0x%x 0x%x (expected POLLNVAL, "
		    "0, POLLIN)\n", what, pfd[0].revents, pfd[1].revents,
		    pfd[2].revents);
		failures++;
	}
}

int
main(void)
{
	struct timespec ts = { 10, 0 };
	struct pollfd pfd[3];
	int fds[2], closed;

	alarm(30);
	if (pipe(fds) != 0 || write(fds[1], "x", 1) != 1) {
		fail("pipe");
		return 1;
	}
	closed = dup(fds[0]);
	close(closed);

	pfd[0].fd = closed;
	pfd[0].events = POLLIN;
	pfd[1].fd = -1;
	pfd[1].events = POLLIN;
	pfd[2].fd = fds[0];
	pfd[2].events = POLLIN;

	/* The time limits are long: the calls must return at once. */
	check("poll with a closed descriptor", poll(pfd, 3, 10000), pfd);
	check("ppoll with a closed descriptor", ppoll(pfd, 3, &ts, NULL), pfd);

	/* Only the closed descriptor: POLLNVAL, without a wait. */
	if (poll(pfd, 1, 10000) != 1 || pfd[0].revents != POLLNVAL)
		fail("poll with only a closed descriptor");

	return failures != 0;
}
