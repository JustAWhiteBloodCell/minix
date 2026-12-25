/*
 * kq_empty: EVFILT_EMPTY and EV_CLEAR on a UNIX domain socket, as the
 * inotify emulation of libinotify uses them (GIO file monitors of LXQt).
 *
 * It checks that:
 * - one kevent call adds EVFILT_USER, EVFILT_WRITE with NOTE_LOWAT and
 *   EVFILT_EMPTY with EV_CLEAR on one end of a socket pair;
 * - EVFILT_EMPTY reports an empty send buffer one time, with data 0, and
 *   EV_CLEAR stops more reports while the buffer stays empty;
 * - after a send, EVFILT_EMPTY does not report while the peer has not read
 *   the data, and reports when the peer has read all of it;
 * - EVFILT_EMPTY on a pipe fails with EINVAL.
 *
 * Root cause that it shows if it fails: the select code of VFS had only
 * the read, write and error operations, and the socket drivers had no test
 * for an empty send buffer. VFS refused EVFILT_EMPTY, and libinotify could
 * not make its worker. Also, VFS made EVFILT_WRITE and EVFILT_EMPTY
 * level-triggered with EV_CLEAR: the worker of libinotify got the same
 * event again in each kevent call and used all the CPU.
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/types.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/wait.h>

#include <errno.h>
#include <limits.h>
#include <stdint.h>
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

static const struct timespec short_wait = { 0, 300000000 };
static const struct timespec long_wait = { 5, 0 };

/*
 * Give the count of EVFILT_EMPTY events of kevent calls until a call gives no
 * event in time 'ts', or -1. A call can give the other events of the socket
 * first.
 */
static int
count_empty(int kq, const struct timespec *ts, int64_t *data)
{
	struct kevent ev[4];
	int i, n, calls, empty;

	empty = 0;
	for (calls = 0; calls < 10; calls++) {
		n = kevent(kq, NULL, 0, ev, 4, ts);
		if (n < 0)
			return -1;
		if (n == 0)
			break;
		for (i = 0; i < n; i++)
			if (ev[i].filter == EVFILT_EMPTY) {
				empty++;
				if (data != NULL)
					*data = ev[i].data;
			}
	}
	return empty;
}

int
main(void)
{
	struct kevent ch[3];
	char buf[100];
	int kq, sv[2], p[2], n, status;
	int64_t data = -1;
	pid_t pid;

	alarm(60);
	kq = kqueue();
	CHECK(kq >= 0, "kqueue");
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");

	EV_SET(&ch[0], sv[0], EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, 0);
	EV_SET(&ch[1], sv[0], EVFILT_WRITE, EV_ADD | EV_ENABLE | EV_CLEAR,
	    NOTE_LOWAT, INT_MAX, 0);
	EV_SET(&ch[2], sv[0], EVFILT_EMPTY, EV_ADD | EV_CLEAR, 0, 0, 0);
	n = kevent(kq, ch, 3, NULL, 0, NULL);
	CHECK(n == 0, "add EVFILT_USER, EVFILT_WRITE, EVFILT_EMPTY: %d", n);

	n = count_empty(kq, &short_wait, &data);
	CHECK(n == 1 && data == 0, "empty buffer: %d reports, data %jd", n,
	    (intmax_t) data);
	n = count_empty(kq, &short_wait, NULL);
	CHECK(n == 0, "EV_CLEAR: %d more reports of an empty buffer", n);

	memset(buf, 'x', sizeof(buf));
	CHECK(write(sv[0], buf, sizeof(buf)) == sizeof(buf), "write");
	n = count_empty(kq, &short_wait, NULL);
	CHECK(n == 0, "%d reports with data in the buffer", n);

	pid = fork();
	if (pid == 0) {
		struct timespec delay = { 0, 300000000 };

		nanosleep(&delay, NULL);
		_exit(read(sv[1], buf, sizeof(buf)) == sizeof(buf) ? 0 : 1);
	}
	CHECK(pid > 0, "fork");
	n = count_empty(kq, &long_wait, NULL);
	CHECK(n == 1, "%d reports after the peer read the data", n);
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0, "reader status 0x%x", status);
	n = count_empty(kq, &short_wait, NULL);
	CHECK(n == 0, "EV_CLEAR after the read: %d more reports", n);

	CHECK(pipe(p) == 0, "pipe");
	EV_SET(&ch[0], p[1], EVFILT_EMPTY, EV_ADD, 0, 0, 0);
	n = kevent(kq, ch, 1, NULL, 0, NULL);
	CHECK(n == -1 && errno == EINVAL, "EVFILT_EMPTY on a pipe: %d", n);

	if (!fail)
		printf("PASS\n");
	return fail;
}
