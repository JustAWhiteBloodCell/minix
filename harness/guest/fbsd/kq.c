/*
 * kq: kqueue(2) and kevent(2) of a FreeBSD program (docs/freebsd-compat.md,
 * group 2). It checks EVFILT_READ and EVFILT_WRITE on a pipe with udata;
 * EV_EOF; EVFILT_TIMER in milliseconds and in microseconds; EVFILT_SIGNAL;
 * EVFILT_PROC with NOTE_EXIT; EVFILT_VNODE with NOTE_WRITE; EV_DELETE;
 * more than 32 changes in one call; kqueuex(KQUEUE_CLOEXEC);
 * EVFILT_USER with NOTE_TRIGGER and NOTE_FFOR; and EVFILT_EMPTY with
 * EV_CLEAR on a socket pair, as libinotify uses it.
 *
 * Root cause that it shows if it fails: the kevent translation of the shim
 * (sys_kq.c of minix/compat/fbsdshim).
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/types.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int fail;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf(" (errno %d)\n", errno);				\
		fail = 1;						\
	}								\
} while (0)

static const struct timespec two_s = { 2, 0 };

/*
 * Give the count of EVFILT_EMPTY events of kevent calls until a call gives no
 * event in 'ms' milliseconds, or -1. A call can give the other events first.
 */
static int
empty_reports(int kq, long ms)
{
	struct kevent ev[4];
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000 };
	int i, n, calls, empty = 0;

	for (calls = 0; calls < 10; calls++) {
		if ((n = kevent(kq, NULL, 0, ev, 4, &ts)) < 0)
			return -1;
		if (n == 0)
			break;
		for (i = 0; i < n; i++)
			if (ev[i].filter == EVFILT_EMPTY && ev[i].data == 0)
				empty++;
	}
	return empty;
}

/* The kevent calls of the worker of libinotify on its socket. */
static void
check_empty(void)
{
	struct kevent ch[3];
	char buf[64];
	int kq, sv[2], n;

	kq = kqueue();
	socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
	EV_SET(&ch[0], sv[0], EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, 0);
	EV_SET(&ch[1], sv[0], EVFILT_WRITE, EV_ADD | EV_ENABLE | EV_CLEAR,
	    NOTE_LOWAT, INT_MAX, 0);
	EV_SET(&ch[2], sv[0], EVFILT_EMPTY, EV_ADD | EV_CLEAR, 0, 0, 0);
	n = kevent(kq, ch, 3, NULL, 0, NULL);
	CHECK(n == 0, "add EVFILT_EMPTY: %d", n);
	n = empty_reports(kq, 300);
	CHECK(n == 1, "EVFILT_EMPTY: %d reports of an empty buffer", n);
	n = empty_reports(kq, 300);
	CHECK(n == 0, "EVFILT_EMPTY EV_CLEAR: %d more reports", n);
	memset(buf, 'e', sizeof(buf));
	write(sv[0], buf, sizeof(buf));
	n = empty_reports(kq, 300);
	CHECK(n == 0, "EVFILT_EMPTY: %d reports with data in the buffer", n);
	read(sv[1], buf, sizeof(buf));
	n = empty_reports(kq, 2000);
	CHECK(n == 1, "EVFILT_EMPTY: %d reports after the read", n);
	close(sv[0]);
	close(sv[1]);
	close(kq);
}

static long
ms_since(const struct timespec *t0)
{
	struct timespec t1;

	clock_gettime(CLOCK_MONOTONIC, &t1);
	return (t1.tv_sec - t0->tv_sec) * 1000 +
	    (t1.tv_nsec - t0->tv_nsec) / 1000000;
}

int
main(int argc, char **argv)
{
	struct kevent ch[40], ev[8];
	struct timespec t0;
	int kq, p[2], q[40][2], fd, i, n, status;
	char marker;
	pid_t pid;
	long ms;

	(void) argc;
	alarm(60);
	kq = kqueue();
	CHECK(kq >= 0, "kqueue");

	pipe(p);
	EV_SET(&ch[0], p[0], EVFILT_READ, EV_ADD, 0, 0, &marker);
	EV_SET(&ch[1], p[1], EVFILT_WRITE, EV_ADD | EV_ONESHOT, 0, 0, NULL);
	n = kevent(kq, ch, 2, ev, 8, &two_s);
	CHECK(n == 1 && ev[0].filter == EVFILT_WRITE &&
	    (int) ev[0].ident == p[1] && ev[0].data > 0,
	    "EVFILT_WRITE: n %d filter %d", n, n > 0 ? ev[0].filter : 0);
	write(p[1], "abc", 3);
	n = kevent(kq, NULL, 0, ev, 8, &two_s);
	CHECK(n == 1 && ev[0].filter == EVFILT_READ && ev[0].data == 3 &&
	    ev[0].udata == &marker, "EVFILT_READ: n %d data %jd", n,
	    n > 0 ? (intmax_t) ev[0].data : (intmax_t) -1);
	close(p[1]);
	n = kevent(kq, NULL, 0, ev, 8, &two_s);
	CHECK(n == 1 && (ev[0].flags & EV_EOF), "EV_EOF: n %d flags 0x%x", n,
	    n > 0 ? ev[0].flags : 0);
	EV_SET(&ch[0], p[0], EVFILT_READ, EV_DELETE, 0, 0, NULL);
	CHECK(kevent(kq, ch, 1, NULL, 0, NULL) == 0, "EV_DELETE");
	close(p[0]);

	clock_gettime(CLOCK_MONOTONIC, &t0);
	EV_SET(&ch[0], 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, 0, 100, NULL);
	n = kevent(kq, ch, 1, ev, 8, &two_s);
	ms = ms_since(&t0);
	CHECK(n == 1 && ev[0].filter == EVFILT_TIMER && ms >= 80 && ms < 1500,
	    "EVFILT_TIMER 100 ms: n %d after %ld ms", n, ms);
	clock_gettime(CLOCK_MONOTONIC, &t0);
	EV_SET(&ch[0], 2, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_USECONDS,
	    300000, NULL);
	n = kevent(kq, ch, 1, ev, 8, &two_s);
	ms = ms_since(&t0);
	CHECK(n == 1 && ms >= 250 && ms < 1500,
	    "EVFILT_TIMER 300000 us: n %d after %ld ms", n, ms);

	signal(SIGUSR1, SIG_IGN);
	EV_SET(&ch[0], SIGUSR1, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
	kevent(kq, ch, 1, NULL, 0, NULL);
	kill(getpid(), SIGUSR1);
	n = kevent(kq, NULL, 0, ev, 8, &two_s);
	CHECK(n == 1 && ev[0].filter == EVFILT_SIGNAL &&
	    ev[0].ident == SIGUSR1 && ev[0].data == 1, "EVFILT_SIGNAL: n %d", n);

	if ((pid = fork()) == 0) {
		usleep(200000);
		_exit(7);
	}
	EV_SET(&ch[0], pid, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, NULL);
	CHECK(kevent(kq, ch, 1, NULL, 0, NULL) == 0, "EVFILT_PROC add");
	n = kevent(kq, NULL, 0, ev, 8, &two_s);
	CHECK(n == 1 && ev[0].filter == EVFILT_PROC &&
	    (ev[0].fflags & NOTE_EXIT) && WIFEXITED(ev[0].data) &&
	    WEXITSTATUS(ev[0].data) == 7, "EVFILT_PROC NOTE_EXIT: n %d", n);
	waitpid(pid, &status, 0);

	fd = open("/tmp/kq.tmp", O_RDWR | O_CREAT | O_TRUNC, 0600);
	EV_SET(&ch[0], fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE, 0,
	    NULL);
	kevent(kq, ch, 1, NULL, 0, NULL);
	write(fd, "x", 1);
	n = kevent(kq, NULL, 0, ev, 8, &two_s);
	CHECK(n == 1 && ev[0].filter == EVFILT_VNODE &&
	    (ev[0].fflags & NOTE_WRITE), "EVFILT_VNODE NOTE_WRITE: n %d", n);
	close(fd);
	unlink("/tmp/kq.tmp");

	/* 40 changes in one call: more than one batch of the shim. */
	for (i = 0; i < 40; i++) {
		pipe(q[i]);
		EV_SET(&ch[i], q[i][0], EVFILT_READ, EV_ADD, 0, 0, NULL);
	}
	write(q[39][1], "z", 1);
	n = kevent(kq, ch, 40, ev, 8, &two_s);
	CHECK(n == 1 && (int) ev[0].ident == q[39][0],
	    "40 changes: n %d", n);
	for (i = 0; i < 40; i++) {
		close(q[i][0]);
		close(q[i][1]);
	}
	close(kq);

	kq = kqueuex(KQUEUE_CLOEXEC);
	CHECK(kq >= 0 && fcntl(kq, F_GETFD) == FD_CLOEXEC, "kqueuex");

	EV_SET(&ch[0], 7, EVFILT_USER, EV_ADD | EV_CLEAR, NOTE_FFCOPY | 1, 0,
	    &marker);
	EV_SET(&ch[1], 7, EVFILT_USER, 0, NOTE_TRIGGER | NOTE_FFOR | 4, 9,
	    NULL);
	n = kevent(kq, ch, 2, ev, 8, &two_s);
	CHECK(n == 1 && ev[0].filter == EVFILT_USER && ev[0].ident == 7 &&
	    ev[0].fflags == 5 && ev[0].data == 9 && ev[0].udata == &marker,
	    "EVFILT_USER: n %d filter %d fflags %#x", n,
	    n > 0 ? ev[0].filter : 0, n > 0 ? ev[0].fflags : 0);
	close(kq);

	check_empty();

	printf("%s: %s\n", argv[0], fail ? "FAIL" : "PASS");
	return fail;
}
