/*
 * kqueue: user events (EVFILT_USER).
 *
 * A user event triggers with NOTE_TRIGGER, also from a different thread
 * while kevent(2) waits. The operations NOTE_FFAND, NOTE_FFOR and
 * NOTE_FFCOPY change the flags of the event, and the report gives the flags
 * and the data. Without EV_CLEAR the event stays triggered; with EV_CLEAR a
 * report clears it. EV_DELETE removes it.
 *
 * Root cause: VFS had no EVFILT_USER filter: kevent(2) gave EINVAL. Event
 * loops (for example of FreeBSD programs) use the filter to wake a thread
 * that waits in kevent(2).
 */
#include <sys/types.h>
#include <sys/event.h>
#include <sys/time.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;
static int kq;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d)\n", what, errno);
	failures++;
}

static int
change(uintptr_t ident, uint32_t flags, uint32_t fflags, int64_t data)
{
	struct kevent kev;

	EV_SET(&kev, ident, EVFILT_USER, flags, fflags, data, 0);
	return kevent(kq, &kev, 1, NULL, 0, NULL);
}

/* Collect the events with a time-out of 'ms'. */
static int
collect(struct kevent *ev, int n, int ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (ms % 1000) * 1000000L;
	return kevent(kq, NULL, 0, ev, n, &ts);
}

static void *
trigger_later(void *arg)
{
	(void) arg;
	usleep(100000);
	if (change(2, 0, NOTE_TRIGGER, 0) != 0)
		fail("NOTE_TRIGGER from a thread");
	return NULL;
}

int
main(void)
{
	struct kevent ev[4];
	struct timeval t0, t1;
	pthread_t t;
	long ms;
	int n;

	alarm(30);
	if ((kq = kqueue()) < 0) {
		fail("kqueue");
		return 1;
	}

	/* Add, then trigger with flag operations. */
	if (change(1, EV_ADD, NOTE_FFCOPY | 0x0f, 0) != 0)
		fail("EV_ADD of a user event");
	if (collect(ev, 4, 0) != 0)
		fail("a user event is ready before a trigger");
	if (change(1, 0, NOTE_FFAND | 0x3c, 0) != 0 ||
	    change(1, 0, NOTE_FFOR | 0x100, 0) != 0 ||
	    change(1, 0, NOTE_TRIGGER, 42) != 0)
		fail("changes of a user event");
	n = collect(ev, 4, 0);
	if (n != 1 || ev[0].ident != 1 || ev[0].filter != EVFILT_USER ||
	    ev[0].fflags != 0x10c || ev[0].data != 42) {
		printf("FAIL: report of a user event: n %d ident %lu fflags %#x "
		    "data %lld\n", n, n > 0 ? (unsigned long) ev[0].ident : 0UL,
		    n > 0 ? ev[0].fflags : 0,
		    n > 0 ? (long long) ev[0].data : 0LL);
		failures++;
	}
	/* Without EV_CLEAR, the event stays triggered. */
	if (collect(ev, 4, 0) != 1)
		fail("a user event without EV_CLEAR stays triggered");
	if (change(1, EV_DELETE, 0, 0) != 0 || collect(ev, 4, 0) != 0)
		fail("EV_DELETE of a user event");

	/* EV_CLEAR, and a trigger from a thread while kevent waits. */
	if (change(2, EV_ADD | EV_CLEAR, 0, 0) != 0)
		fail("EV_ADD with EV_CLEAR");
	gettimeofday(&t0, NULL);
	pthread_create(&t, NULL, trigger_later, NULL);
	n = collect(ev, 4, 5000);
	gettimeofday(&t1, NULL);
	pthread_join(t, NULL);
	ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_usec - t0.tv_usec) / 1000;
	if (n != 1 || ev[0].ident != 2 || ms >= 2000) {
		printf("FAIL: a trigger from a thread: n %d after %ld ms\n", n,
		    ms);
		failures++;
	}
	if (collect(ev, 4, 0) != 0)
		fail("a report with EV_CLEAR clears the user event");

	if (failures == 0)
		printf("ok\n");
	return failures != 0;
}
