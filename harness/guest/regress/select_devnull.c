/*
 * select(2) and poll(2) on a device of a driver that has no select hook.
 *
 * Root cause: libchardriver replied EBADF to a select request if the
 * driver had no cdr_select hook. The memory driver (/dev/null, /dev/zero)
 * has no hook. Thus select failed with EBADF for an open descriptor of
 * /dev/null, and poll failed also (libc makes poll with select). ssh with
 * its standard input from /dev/null stopped with "poll: Bad file
 * descriptor". A device without a select hook is always ready for read
 * and write, as with seltrue(9) of NetBSD.
 */
#include <sys/select.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
check_device(const char *path)
{
	struct pollfd pfd;
	struct timeval tv;
	fd_set rd, wr;
	int fd, r;

	if ((fd = open(path, O_RDWR)) == -1) {
		printf("FAIL: open %s: %s\n", path, strerror(errno));
		failures++;
		return;
	}

	FD_ZERO(&rd);
	FD_ZERO(&wr);
	FD_SET(fd, &rd);
	FD_SET(fd, &wr);
	tv.tv_sec = 5;
	tv.tv_usec = 0;
	r = select(fd + 1, &rd, &wr, NULL, &tv);
	if (r != 2 || !FD_ISSET(fd, &rd) || !FD_ISSET(fd, &wr)) {
		printf("FAIL: select on %s gives %d (%s), read %d, write %d; "
		    "expected 2, both ready\n", path, r,
		    r == -1 ? strerror(errno) : "no error",
		    FD_ISSET(fd, &rd) != 0, FD_ISSET(fd, &wr) != 0);
		failures++;
	}

	pfd.fd = fd;
	pfd.events = POLLIN | POLLOUT;
	pfd.revents = 0;
	r = poll(&pfd, 1, 5000);
	if (r != 1 || pfd.revents != (POLLIN | POLLOUT)) {
		printf("FAIL: poll on %s gives %d (%s), revents 0x%x; "
		    "expected 1, POLLIN|POLLOUT\n", path, r,
		    r == -1 ? strerror(errno) : "no error", pfd.revents);
		failures++;
	}
	close(fd);
}

int
main(void)
{
	alarm(30);
	check_device("/dev/null");
	check_device("/dev/zero");
	if (failures == 0)
		printf("select and poll on /dev/null and /dev/zero: ok\n");
	return failures != 0;
}
