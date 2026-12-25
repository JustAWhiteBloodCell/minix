/*
 * poll(2) reports POLLHUP on a pipe whose other end is closed.
 *
 * Root cause: libc made poll() with select(2), and select has no hang-up:
 * poll never gave POLLHUP. The monitor thread of libudev-devd waits for
 * POLLHUP on the write end of a pipe (events 0) to know that it must
 * stop; the X server waited for that thread for ever when it ended.
 *
 * The checks:
 * - The write end of a pipe without a reader: POLLHUP, also with events 0,
 *   and not POLLOUT (POSIX: POLLHUP and POLLOUT do not come together).
 * - The read end of a pipe without a writer: POLLIN and POLLHUP.
 * - An open pipe with data: POLLIN, no POLLHUP.
 * - A poll that waits on the write end with events 0 ends when a different
 *   thread closes the read end (the case of libudev-devd).
 * - The read end of a FIFO that has had no writer: no POLLHUP, so that a
 *   reader can wait for the first writer.
 */
#include <sys/stat.h>
#include <sys/time.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: ");					\
		printf(__VA_ARGS__);					\
		printf("\n");						\
		failures++;						\
	}								\
} while (0)

static short
poll1(int fd, short events, int timeout, int *count)
{
	struct pollfd p;

	p.fd = fd;
	p.events = events;
	p.revents = 0;
	*count = poll(&p, 1, timeout);
	return p.revents;
}

static void *
close_later(void *arg)
{
	usleep(500000);
	close(*(int *) arg);
	return NULL;
}

int
main(void)
{
	char fifo[] = "/tmp/poll_hup.fifo";
	struct timeval t0, t1;
	pthread_t thread;
	int p[2], fd, n;
	short rev;
	long ms;

	alarm(30);

	pipe(p);
	close(p[0]);
	rev = poll1(p[1], 0, 1000, &n);
	CHECK(n == 1 && rev == POLLHUP, "write end, no reader, events 0: "
	    "poll %d, revents %#x (POLLHUP %#x)", n, rev, POLLHUP);
	rev = poll1(p[1], POLLOUT, 1000, &n);
	CHECK(n == 1 && rev == POLLHUP, "write end, no reader, POLLOUT: "
	    "poll %d, revents %#x (POLLHUP %#x only)", n, rev, POLLHUP);
	close(p[1]);

	pipe(p);
	close(p[1]);
	rev = poll1(p[0], POLLIN, 1000, &n);
	CHECK(n == 1 && rev == (POLLIN | POLLHUP), "read end, no writer: "
	    "poll %d, revents %#x (POLLIN|POLLHUP %#x)", n, rev,
	    POLLIN | POLLHUP);
	close(p[0]);

	pipe(p);
	write(p[1], "x", 1);
	rev = poll1(p[0], POLLIN, 1000, &n);
	CHECK(n == 1 && rev == POLLIN, "open pipe with data: poll %d, "
	    "revents %#x (POLLIN %#x)", n, rev, POLLIN);
	rev = poll1(p[1], 0, 0, &n);
	CHECK(n == 0 && rev == 0, "write end with a reader, events 0: poll %d, "
	    "revents %#x (none)", n, rev);

	/* A different thread closes the read end while poll waits. */
	gettimeofday(&t0, NULL);
	pthread_create(&thread, NULL, close_later, &p[0]);
	rev = poll1(p[1], 0, 10000, &n);
	gettimeofday(&t1, NULL);
	pthread_join(thread, NULL);
	ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_usec - t0.tv_usec) / 1000;
	CHECK(n == 1 && rev == POLLHUP && ms < 5000, "poll on the write end "
	    "(events 0) while a thread closes the read end: poll %d, revents "
	    "%#x after %ld ms", n, rev, ms);
	close(p[1]);

	unlink(fifo);
	if (mkfifo(fifo, 0600) != 0) {
		printf("FAIL: mkfifo: %s\n", strerror(errno));
		failures++;
	} else {
		fd = open(fifo, O_RDONLY | O_NONBLOCK);
		rev = poll1(fd, POLLIN, 0, &n);
		CHECK(!(rev & POLLHUP), "read end of a FIFO with no writer "
		    "yet: revents %#x (no POLLHUP)", rev);
		close(fd);
		unlink(fifo);
	}

	if (failures == 0)
		printf("poll_hup: all checks pass\n");
	return failures != 0;
}
