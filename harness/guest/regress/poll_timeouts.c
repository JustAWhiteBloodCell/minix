/*
 * Call poll(2) COUNT times on an empty pipe with a time-out of 5 ms. VFS sets an
 * alarm for each time-out, and the clock notifies VFS. The harness uses this
 * program (_vfs_notify_order() in harness/mxh/suites.py).
 *
 * Usage: poll_timeouts COUNT
 */
#include <err.h>
#include <poll.h>
#include <stdlib.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	struct pollfd pfd;
	int fds[2], n;

	if (argc != 2)
		errx(1, "usage: poll_timeouts COUNT");
	if (pipe(fds) == -1)
		err(1, "pipe");
	pfd.fd = fds[0];
	pfd.events = POLLIN;
	for (n = atoi(argv[1]); n > 0; n--)
		if (poll(&pfd, 1, 5) != 0)
			errx(1, "poll did not end with a time-out");
	return 0;
}
