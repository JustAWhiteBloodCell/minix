/*
 * poll(2) reports POLLHUP, and kqueue(2) reports EV_EOF, on a socket that
 * can neither receive nor send.
 *
 * Root cause: VFS sent only the read, write, error and empty operations to
 * the socket drivers, and libsockevent had no test for the end of a
 * connection. Thus poll gave no POLLHUP on a socket, and kqueue gave EV_EOF
 * on a socket only for a pending error. GLib and the FreeBSD programs on the
 * shim wait for POLLHUP or EV_EOF to know that the peer has gone.
 *
 * The checks, on AF_UNIX stream sockets:
 * - The peer closes: POLLHUP and POLLIN, POLLHUP also with events 0, and
 *   not POLLOUT.
 * - The peer shuts down only its send side: POLLIN, no POLLHUP.
 * - An open connection with data: POLLIN, no POLLHUP.
 * - A poll that waits with events 0 ends when a different thread closes
 *   the peer.
 * - kqueue: EVFILT_READ and EVFILT_WRITE give EV_EOF after the peer
 *   closes; EVFILT_READ with data from an open peer gives no EV_EOF.
 * - kqueue: a kevent that waits on EVFILT_READ ends with EV_EOF when a
 *   different thread closes the peer.
 */
#include <sys/types.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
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

static void
pair(int sv[2])
{
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		printf("FAIL: socketpair: %s\n", strerror(errno));
		failures++;
		sv[0] = sv[1] = -1;
	}
}

/* Add an event for 'fd' with filter 'filter' to a new kqueue, and give one
 * report in 'kev'. Return the count of kevent, or -1.
 */
static int
kq1(int fd, short filter, int ms, struct kevent *kev)
{
	struct kevent ch;
	struct timespec ts;
	int kq, n;

	if ((kq = kqueue()) < 0)
		return -1;
	EV_SET(&ch, fd, filter, EV_ADD, 0, 0, 0);
	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (ms % 1000) * 1000000L;
	memset(kev, 0, sizeof(*kev));
	if (kevent(kq, &ch, 1, NULL, 0, NULL) != 0)
		n = -1;
	else
		n = kevent(kq, NULL, 0, kev, 1, &ts);
	close(kq);
	return n;
}

int
main(void)
{
	struct kevent kev;
	pthread_t t;
	short rev;
	int sv[2], n;

	alarm(30);

	/* The peer closes. */
	pair(sv);
	close(sv[1]);
	rev = poll1(sv[0], POLLIN | POLLOUT, 0, &n);
	CHECK(n == 1 && (rev & POLLHUP),
	    "closed peer: no POLLHUP (count %d, revents 0x%x)", n, rev);
	CHECK(rev & POLLIN, "closed peer: no POLLIN (revents 0x%x)", rev);
	CHECK(!(rev & POLLOUT), "closed peer: POLLOUT with POLLHUP "
	    "(revents 0x%x)", rev);
	rev = poll1(sv[0], 0, 0, &n);
	CHECK(n == 1 && rev == POLLHUP,
	    "closed peer, events 0: count %d, revents 0x%x", n, rev);
	n = kq1(sv[0], EVFILT_READ, 0, &kev);
	CHECK(n == 1 && (kev.flags & EV_EOF),
	    "closed peer: EVFILT_READ without EV_EOF (count %d, flags 0x%x)",
	    n, kev.flags);
	n = kq1(sv[0], EVFILT_WRITE, 0, &kev);
	CHECK(n == 1 && (kev.flags & EV_EOF),
	    "closed peer: EVFILT_WRITE without EV_EOF (count %d, flags 0x%x)",
	    n, kev.flags);
	close(sv[0]);

	/* The peer shuts down its send side only. */
	pair(sv);
	shutdown(sv[1], SHUT_WR);
	rev = poll1(sv[0], POLLIN, 0, &n);
	CHECK(n == 1 && (rev & POLLIN) && !(rev & POLLHUP),
	    "peer shut down for send: count %d, revents 0x%x", n, rev);
	close(sv[0]);
	close(sv[1]);

	/* An open connection with data. */
	pair(sv);
	(void) write(sv[1], "x", 1);
	rev = poll1(sv[0], POLLIN, 0, &n);
	CHECK(n == 1 && rev == POLLIN,
	    "open peer with data: count %d, revents 0x%x", n, rev);
	n = kq1(sv[0], EVFILT_READ, 0, &kev);
	CHECK(n == 1 && !(kev.flags & EV_EOF),
	    "open peer with data: count %d, flags 0x%x", n, kev.flags);
	close(sv[0]);
	close(sv[1]);

	/* A poll that waits, with events 0. */
	pair(sv);
	pthread_create(&t, NULL, close_later, &sv[1]);
	rev = poll1(sv[0], 0, 5000, &n);
	CHECK(n == 1 && rev == POLLHUP,
	    "waiting poll, events 0: count %d, revents 0x%x", n, rev);
	pthread_join(t, NULL);
	close(sv[0]);

	/* A kevent that waits. */
	pair(sv);
	pthread_create(&t, NULL, close_later, &sv[1]);
	n = kq1(sv[0], EVFILT_READ, 5000, &kev);
	CHECK(n == 1 && (kev.flags & EV_EOF),
	    "waiting kevent: count %d, flags 0x%x", n, kev.flags);
	pthread_join(t, NULL);
	close(sv[0]);

	if (failures == 0)
		printf("sock_hup: all checks pass\n");
	return failures != 0;
}
