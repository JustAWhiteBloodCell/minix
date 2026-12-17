/*
 * Check the event device of devman, /dev/devctl. The caller must stop
 * devmand first (devmand is the usual reader). The program:
 *
 * 1. opens /dev/devctl, and checks that a second open fails with EBUSY
 *    (the device has one reader);
 * 2. reads the queued events without a wait (O_NONBLOCK, until EAGAIN);
 * 3. writes "ready" to the standard output, and waits with select(2) until
 *    an event comes; the caller then adds the device "mxhtest";
 * 4. reads the event, which must be "ADD .../mxhtest ...";
 * 5. reads again without O_NONBLOCK; the caller removes the device after
 *    some seconds; the read must wait, and then give "REMOVE .../mxhtest".
 *
 * The output is "ok", or a "FAIL" line for each failed step.
 */
#include <sys/select.h>
#include <sys/time.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DEVCTL		"/dev/devctl"
#define WAIT_SECONDS	20

static int failures;

static void fail(const char *what)
{
	printf("FAIL %s\n", what);
	failures++;
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(void)
{
	char buf[256];
	struct timeval tv;
	fd_set set;
	double start;
	ssize_t n;
	int fd, fd2, flags, r;

	if ((fd = open(DEVCTL, O_RDONLY)) < 0) {
		printf("FAIL open %s: %s\n", DEVCTL, strerror(errno));
		return 1;
	}
	fd2 = open(DEVCTL, O_RDONLY);
	if (fd2 >= 0 || errno != EBUSY)
		fail("a second open of " DEVCTL " gives EBUSY");
	if (fd2 >= 0)
		close(fd2);

	flags = fcntl(fd, F_GETFL);
	fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	while ((n = read(fd, buf, sizeof(buf))) > 0)
		;
	if (n != -1 || errno != EAGAIN)
		fail("a read without a wait gives EAGAIN when no event is queued");

	printf("ready\n");
	fflush(stdout);

	FD_ZERO(&set);
	FD_SET(fd, &set);
	tv.tv_sec = WAIT_SECONDS;
	tv.tv_usec = 0;
	r = select(fd + 1, &set, NULL, NULL, &tv);
	if (r != 1 || !FD_ISSET(fd, &set)) {
		fail("select(2) gives the device readable when an event comes");
	} else {
		n = read(fd, buf, sizeof(buf) - 1);
		buf[n > 0 ? n : 0] = '\0';
		if (n <= 0 || strncmp(buf, "ADD ", 4) != 0 ||
		    strstr(buf, "/mxhtest/ ") == NULL)
			fail("the event is ADD of mxhtest");
	}

	fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
	start = now();
	n = read(fd, buf, sizeof(buf) - 1);
	buf[n > 0 ? n : 0] = '\0';
	if (n <= 0 || strncmp(buf, "REMOVE ", 7) != 0 ||
	    strstr(buf, "/mxhtest/ ") == NULL)
		fail("a read that waits gives REMOVE of mxhtest");
	else if (now() - start < 1.0)
		fail("the read waits until the event comes");

	close(fd);
	if (failures == 0)
		printf("ok\n");
	return failures != 0;
}
