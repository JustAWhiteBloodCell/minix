/*
 * Check kqueue(2) and kevent(2): EVFILT_READ and EVFILT_WRITE on pipes,
 * sockets, character devices and files, EVFILT_TIMER, the flags EV_ADD,
 * EV_DELETE, EV_ENABLE, EV_DISABLE and EV_ONESHOT, errors, time-outs,
 * signals, and select(2) on a kqueue.
 */
#include <sys/event.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int failures;
static volatile sig_atomic_t got_signal;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	if (!ok)
		failures++;
}

static void on_signal(int sig)
{
	(void)sig;
	got_signal++;
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* Change one event; give the result of kevent. */
static int change(int kq, uintptr_t ident, uint32_t filter, uint32_t flags,
	int64_t data, intptr_t udata)
{
	struct kevent ev;

	EV_SET(&ev, ident, filter, flags, 0, data, udata);
	return kevent(kq, &ev, 1, NULL, 0, NULL);
}

/* Get the events without a wait. */
static int poll_events(int kq, struct kevent *evs, int n)
{
	struct timespec zero = { 0, 0 };

	return kevent(kq, NULL, 0, evs, n, &zero);
}

static int readable(int fd)
{
	struct timeval tv = { 0, 0 };
	fd_set set;

	FD_ZERO(&set);
	FD_SET(fd, &set);
	return select(fd + 1, &set, NULL, NULL, &tv) == 1;
}

int main(void)
{
	char path[] = "/tmp/kqueue.XXXXXX", buf[64];
	struct kevent ev[4], chg[2];
	struct sigaction sa;
	struct timespec ts;
	struct stat st;
	int kq, p[2], s[2], fd, null, n, i, status, ok;
	double t;
	pid_t pid;

	kq = kqueue();
	check("kqueue gives a descriptor", kq >= 0);
	check("fstat of a kqueue", fstat(kq, &st) == 0);
	errno = 0;
	check("read of a kqueue fails", read(kq, buf, 1) < 0);
	check("an empty kqueue has no events", poll_events(kq, ev, 4) == 0);

	/* EVFILT_READ on a pipe. */
	pipe(p);
	check("EV_ADD of EVFILT_READ on a pipe",
	    change(kq, p[0], EVFILT_READ, EV_ADD, 0, 42) == 0);
	check("no event for an empty pipe", poll_events(kq, ev, 4) == 0);
	check("select: the kqueue is not readable", !readable(kq));
	write(p[1], "hello", 5);
	check("select: the kqueue is readable", readable(kq));
	n = poll_events(kq, ev, 4);
	check("an event when the pipe has data", n == 1 &&
	    ev[0].ident == (uintptr_t)p[0] && ev[0].filter == EVFILT_READ &&
	    ev[0].udata == 42 && ev[0].data == 5 &&
	    !(ev[0].flags & EV_EOF));
	check("the event comes again while the data stays (level)",
	    poll_events(kq, ev, 4) == 1);
	read(p[0], buf, sizeof(buf));
	check("no event after the read", poll_events(kq, ev, 4) == 0);

	/* EV_DISABLE and EV_ENABLE. */
	change(kq, p[0], EVFILT_READ, EV_DISABLE, 0, 0);
	write(p[1], "x", 1);
	check("EV_DISABLE: no event", poll_events(kq, ev, 4) == 0);
	change(kq, p[0], EVFILT_READ, EV_ENABLE, 0, 0);
	check("EV_ENABLE: the event comes", poll_events(kq, ev, 4) == 1);
	read(p[0], buf, sizeof(buf));

	/* A wait that another process ends. */
	pid = fork();
	if (pid == 0) {
		/* The child does not get the kqueue. */
		int bad = fcntl(kq, F_GETFD) != -1;

		usleep(200000);
		write(p[1], "child", 5);
		_exit(bad);
	}
	t = now();
	n = kevent(kq, NULL, 0, ev, 4, NULL);
	t = now() - t;
	waitpid(pid, &status, 0);
	check("kevent waits for the data of another process",
	    n == 1 && ev[0].data == 5 && t > 0.1);
	check("the child of fork does not get the kqueue",
	    WIFEXITED(status) && WEXITSTATUS(status) == 0);
	read(p[0], buf, sizeof(buf));

	/* Time-out. */
	ts.tv_sec = 0;
	ts.tv_nsec = 300000000;
	t = now();
	n = kevent(kq, NULL, 0, ev, 4, &ts);
	t = now() - t;
	check("kevent with a time-out: 0 after the time",
	    n == 0 && t >= 0.25 && t < 3);

	/* A signal interrupts kevent. */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigaction(SIGALRM, &sa, NULL);
	got_signal = 0;
	alarm(1);
	errno = 0;
	n = kevent(kq, NULL, 0, ev, 4, NULL);
	check("a signal interrupts kevent: EINTR",
	    n == -1 && errno == EINTR && got_signal == 1);

	/* EVFILT_WRITE and EV_EOF. */
	check("EV_ADD of EVFILT_WRITE on a pipe",
	    change(kq, p[1], EVFILT_WRITE, EV_ADD, 0, 7) == 0);
	n = poll_events(kq, ev, 4);
	check("a pipe with space is writable", n == 1 &&
	    ev[0].filter == EVFILT_WRITE && ev[0].data == PIPE_BUF);
	check("EV_DELETE", change(kq, p[1], EVFILT_WRITE, EV_DELETE, 0, 0) ==
	    0);
	errno = 0;
	check("EV_DELETE of an event that is not there: ENOENT",
	    change(kq, p[1], EVFILT_WRITE, EV_DELETE, 0, 0) == -1 &&
	    errno == ENOENT);
	close(p[1]);
	n = poll_events(kq, ev, 4);
	check("a pipe without a writer gives EV_EOF", n == 1 &&
	    (ev[0].flags & EV_EOF) && ev[0].data == 0);
	close(p[0]);
	check("close removes the event", poll_events(kq, ev, 4) == 0);
	errno = 0;
	check("EV_DELETE after close: EBADF",
	    change(kq, p[0], EVFILT_READ, EV_DELETE, 0, 0) == -1 &&
	    errno == EBADF);

	/* Errors go to the event list if it has space. */
	EV_SET(&chg[0], 999, EVFILT_READ, EV_ADD, 0, 0, 0);
	EV_SET(&chg[1], 1, 100, EV_ADD, 0, 0, 0);
	n = kevent(kq, chg, 2, ev, 4, NULL);
	check("errors give EV_ERROR events", n == 2 &&
	    (ev[0].flags & EV_ERROR) && ev[0].data == EBADF &&
	    (ev[1].flags & EV_ERROR) && ev[1].data == EINVAL);
	errno = 0;
	check("an error without space in the list fails",
	    kevent(kq, chg, 1, NULL, 0, NULL) == -1 && errno == EBADF);
	errno = 0;
	check("kevent on a descriptor that is not a kqueue: EBADF",
	    kevent(0, NULL, 0, ev, 1, NULL) == -1 && errno == EBADF);
	errno = 0;
	check("a kqueue cannot watch itself",
	    change(kq, kq, EVFILT_READ, EV_ADD, 0, 0) == -1 &&
	    errno == EINVAL);

	/* Sockets, character devices and files. */
	socketpair(AF_UNIX, SOCK_STREAM, 0, s);
	change(kq, s[0], EVFILT_READ, EV_ADD | EV_ONESHOT, 0, 1);
	check("no event for an empty socket", poll_events(kq, ev, 4) == 0);
	write(s[1], "sock", 4);
	ts.tv_sec = 5;
	ts.tv_nsec = 0;
	n = kevent(kq, NULL, 0, ev, 4, &ts);
	check("a socket with data is readable", n == 1 &&
	    ev[0].ident == (uintptr_t)s[0]);
	check("EV_ONESHOT removes the event after the report",
	    poll_events(kq, ev, 4) == 0 &&
	    change(kq, s[0], EVFILT_READ, EV_DELETE, 0, 0) == -1 &&
	    errno == ENOENT);
	close(s[0]);
	close(s[1]);

	null = open("/dev/null", O_RDWR);
	change(kq, null, EVFILT_WRITE, EV_ADD, 0, 2);
	n = kevent(kq, NULL, 0, ev, 4, &ts);
	check("/dev/null is writable", n == 1 &&
	    ev[0].ident == (uintptr_t)null);
	close(null);

	fd = mkstemp(path);
	unlink(path);
	write(fd, "0123456789", 10);
	lseek(fd, 4, SEEK_SET);
	change(kq, fd, EVFILT_READ, EV_ADD, 0, 3);
	n = poll_events(kq, ev, 4);
	check("a file is readable; data is the bytes after the position",
	    n == 1 && ev[0].data == 6);
	close(fd);

	/* EVFILT_TIMER. */
	check("EV_ADD of a 100 ms timer",
	    change(kq, 1, EVFILT_TIMER, EV_ADD, 100, 5) == 0);
	t = now();
	n = kevent(kq, NULL, 0, ev, 4, NULL);
	t = now() - t;
	check("the timer expires", n == 1 && ev[0].filter == EVFILT_TIMER &&
	    ev[0].ident == 1 && ev[0].data >= 1 && ev[0].udata == 5 &&
	    t < 1);
	usleep(350000);
	n = poll_events(kq, ev, 4);
	check("data counts the expirations", n == 1 && ev[0].data >= 2);
	change(kq, 1, EVFILT_TIMER, EV_DELETE, 0, 0);
	check("EV_ADD of a one-shot timer",
	    change(kq, 2, EVFILT_TIMER, EV_ADD | EV_ONESHOT, 50, 0) == 0);
	n = kevent(kq, NULL, 0, ev, 4, NULL);
	usleep(200000);
	check("a one-shot timer expires once",
	    n == 1 && poll_events(kq, ev, 4) == 0);
	errno = 0;
	check("a timer with a period of 0: EINVAL",
	    change(kq, 3, EVFILT_TIMER, EV_ADD, 0, 0) == -1 &&
	    errno == EINVAL);

	/* close of the kqueue. */
	ok = close(kq) == 0;
	errno = 0;
	check("close of the kqueue", ok && kevent(kq, NULL, 0, ev, 1, NULL) ==
	    -1 && errno == EBADF);

	/* Many kqueues. */
	ok = 1;
	for (i = 0; i < 20; i++) {
		if ((kq = kqueue()) < 0) {
			ok = 0;
			break;
		}
		close(kq);
	}
	check("kqueue slots return after close", ok);

	printf("%s\n", failures ? "FAILED" : "all checks passed");
	return failures != 0;
}
