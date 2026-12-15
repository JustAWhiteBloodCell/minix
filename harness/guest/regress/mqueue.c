/*
 * Check POSIX message queues: mq_open(3), mq_send(3), mq_receive(3), the
 * timed calls, mq_getattr(3), mq_setattr(3), mq_notify(3), mq_unlink(3)
 * and select(2) on a queue descriptor. The mqueue driver keeps the queues.
 */
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define QNAME	"/regress_mq"
#define QNAME2	"/regress_mq2"

static int failures;
static volatile sig_atomic_t got_signal;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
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

/* An absolute CLOCK_REALTIME time 'ms' milliseconds from now. */
static struct timespec after_ms(long ms)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += ms / 1000;
	ts.tv_nsec += (ms % 1000) * 1000000L;
	if (ts.tv_nsec >= 1000000000L) {
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000L;
	}
	return ts;
}

static int readable(mqd_t q, int ms)
{
	struct timeval tv;
	fd_set set;

	FD_ZERO(&set);
	FD_SET(q, &set);
	tv.tv_sec = ms / 1000;
	tv.tv_usec = (ms % 1000) * 1000;
	return select(q + 1, &set, NULL, NULL, &tv) == 1 && FD_ISSET(q, &set);
}

static int writable(mqd_t q)
{
	struct timeval tv = { 0, 0 };
	fd_set set;

	FD_ZERO(&set);
	FD_SET(q, &set);
	return select(q + 1, NULL, &set, NULL, &tv) == 1 && FD_ISSET(q, &set);
}

int main(void)
{
	struct mq_attr attr, oattr;
	struct sigaction sa;
	struct sigevent sev;
	struct timespec ts;
	struct stat st;
	char buf[128];
	unsigned prio;
	mqd_t q, q2;
	ssize_t n;
	double t;
	pid_t pid;
	int status, i, ok;

	mq_unlink(QNAME);
	mq_unlink(QNAME2);

	/* Open and the attributes. */
	errno = 0;
	check("mq_open without O_CREAT of a queue that is not there: ENOENT",
	    mq_open(QNAME, O_RDWR) == (mqd_t)-1 && errno == ENOENT);
	errno = 0;
	check("mq_open of a name without a slash: EINVAL",
	    mq_open("regress_mq", O_RDWR | O_CREAT, 0600, NULL) == (mqd_t)-1
	    && errno == EINVAL);
	memset(&attr, 0, sizeof(attr));
	attr.mq_maxmsg = 4;
	attr.mq_msgsize = 64;
	q = mq_open(QNAME, O_RDWR | O_CREAT | O_EXCL, 0600, &attr);
	check("mq_open with O_CREAT and attributes", q != (mqd_t)-1);
	if (q == (mqd_t)-1) {
		printf("mq_open: %s\n", strerror(errno));
		return 1;
	}
	check("a queue descriptor has close-on-exec",
	    (fcntl(q, F_GETFD) & FD_CLOEXEC) != 0);
	errno = 0;
	check("mq_open with O_CREAT|O_EXCL of a queue that is there: EEXIST",
	    mq_open(QNAME, O_RDWR | O_CREAT | O_EXCL, 0600, &attr) ==
	    (mqd_t)-1 && errno == EEXIST);
	check("mq_getattr", mq_getattr(q, &attr) == 0 &&
	    attr.mq_maxmsg == 4 && attr.mq_msgsize == 64 &&
	    attr.mq_curmsgs == 0 && attr.mq_flags == 0);

	/* Priorities: the highest first, then in order of arrival. */
	ok = mq_send(q, "low", 4, 1) == 0 && mq_send(q, "high", 5, 9) == 0 &&
	    mq_send(q, "mid-a", 6, 5) == 0 && mq_send(q, "mid-b", 6, 5) == 0;
	check("mq_send of four messages", ok);
	check("mq_curmsgs is 4", mq_getattr(q, &attr) == 0 &&
	    attr.mq_curmsgs == 4);
	check("select: a full queue is not writable", !writable(q));
	errno = 0;
	check("mq_receive with a buffer smaller than mq_msgsize: EMSGSIZE",
	    mq_receive(q, buf, 10, &prio) < 0 && errno == EMSGSIZE);
	ok = 1;
	{
		static const char *want[] = { "high", "mid-a", "mid-b", "low" };
		static const unsigned wprio[] = { 9, 5, 5, 1 };

		for (i = 0; i < 4; i++) {
			n = mq_receive(q, buf, sizeof(buf), &prio);
			if (n != (ssize_t)strlen(want[i]) + 1 ||
			    strcmp(buf, want[i]) != 0 || prio != wprio[i])
				ok = 0;
		}
	}
	check("mq_receive: order of priority, then of arrival", ok);
	check("select: an empty queue is writable, not readable",
	    writable(q) && !readable(q, 0));

	/* Errors. */
	memset(buf, 'x', sizeof(buf));
	errno = 0;
	check("mq_send of a message larger than mq_msgsize: EMSGSIZE",
	    mq_send(q, buf, 65, 0) < 0 && errno == EMSGSIZE);
	errno = 0;
	check("mq_send with priority MQ_PRIO_MAX: EINVAL",
	    mq_send(q, "x", 1, MQ_PRIO_MAX) < 0 && errno == EINVAL);
	check("mq_send of an empty message", mq_send(q, "", 0, 0) == 0 &&
	    mq_receive(q, buf, sizeof(buf), &prio) == 0);

	/* O_NONBLOCK. */
	memset(&attr, 0, sizeof(attr));
	attr.mq_flags = O_NONBLOCK;
	check("mq_setattr sets O_NONBLOCK", mq_setattr(q, &attr, &oattr) == 0
	    && oattr.mq_flags == 0 && mq_getattr(q, &attr) == 0 &&
	    attr.mq_flags == O_NONBLOCK);
	errno = 0;
	check("mq_receive of an empty queue with O_NONBLOCK: EAGAIN",
	    mq_receive(q, buf, sizeof(buf), NULL) < 0 && errno == EAGAIN);
	for (i = 0; i < 4; i++)
		mq_send(q, "fill", 5, 0);
	errno = 0;
	check("mq_send to a full queue with O_NONBLOCK: EAGAIN",
	    mq_send(q, "fill", 5, 0) < 0 && errno == EAGAIN);
	attr.mq_flags = 0;
	mq_setattr(q, &attr, NULL);

	/* Time-outs. */
	ts = after_ms(300);
	t = now();
	errno = 0;
	n = mq_timedsend(q, "late", 5, 0, &ts);
	t = now() - t;
	check("mq_timedsend to a full queue: ETIMEDOUT after the time",
	    n < 0 && errno == ETIMEDOUT && t >= 0.25 && t < 3);
	ts.tv_sec = 0;
	ts.tv_nsec = -1;
	check("mq_timedreceive with a bad time-out and a message: no error",
	    mq_timedreceive(q, buf, sizeof(buf), NULL, &ts) == 5);
	errno = 0;
	check("mq_timedsend with a bad time-out that must wait: EINVAL",
	    mq_send(q, "fill", 5, 0) == 0 &&
	    mq_timedsend(q, "x", 1, 0, &ts) < 0 && errno == EINVAL);
	for (i = 0; i < 4; i++)
		mq_receive(q, buf, sizeof(buf), NULL);
	ts = after_ms(300);
	t = now();
	errno = 0;
	n = mq_timedreceive(q, buf, sizeof(buf), NULL, &ts);
	t = now() - t;
	check("mq_timedreceive of an empty queue: ETIMEDOUT after the time",
	    n < 0 && errno == ETIMEDOUT && t >= 0.25 && t < 3);
	ts = after_ms(-1000);
	errno = 0;
	check("mq_timedreceive with a time-out in the past: ETIMEDOUT",
	    mq_timedreceive(q, buf, sizeof(buf), NULL, &ts) < 0 &&
	    errno == ETIMEDOUT);
	check("a time-out does not stay for the next mq_send",
	    mq_send(q, "next", 5, 0) == 0 &&
	    mq_receive(q, buf, sizeof(buf), NULL) == 5);

	/* A wait that another process ends. */
	pid = fork();
	if (pid == 0) {
		mqd_t c;

		usleep(200000);
		c = mq_open(QNAME, O_WRONLY);
		_exit(c == (mqd_t)-1 || mq_send(c, "child", 6, 3) != 0);
	}
	n = mq_receive(q, buf, sizeof(buf), &prio);
	waitpid(pid, &status, 0);
	check("mq_receive waits for the message of another process",
	    n == 6 && strcmp(buf, "child") == 0 && prio == 3 &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 0);

	pid = fork();
	if (pid == 0) {
		usleep(200000);
		_exit(mq_send(q, "inherit", 8, 0) != 0);
	}
	check("select: a message of the child makes the queue readable",
	    readable(q, 5000));
	waitpid(pid, &status, 0);
	check("the child uses the descriptor of the parent",
	    WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
	    mq_receive(q, buf, sizeof(buf), NULL) == 8);

	/* A signal interrupts a wait. */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigaction(SIGALRM, &sa, NULL);
	got_signal = 0;
	alarm(1);
	errno = 0;
	n = mq_receive(q, buf, sizeof(buf), NULL);
	check("a signal interrupts mq_receive: EINTR",
	    n < 0 && errno == EINTR && got_signal == 1);

	/* mq_notify. */
	sigaction(SIGUSR1, &sa, NULL);
	memset(&sev, 0, sizeof(sev));
	sev.sigev_notify = SIGEV_SIGNAL;
	sev.sigev_signo = SIGUSR1;
	got_signal = 0;
	check("mq_notify registers", mq_notify(q, &sev) == 0);
	errno = 0;
	q2 = mq_open(QNAME, O_RDWR);
	check("mq_notify of a second registration: EBUSY",
	    q2 != (mqd_t)-1 && mq_notify(q2, &sev) < 0 && errno == EBUSY);
	mq_send(q2, "notify", 7, 0);
	for (i = 0; i < 100 && got_signal == 0; i++)
		usleep(10000);
	check("a message in an empty queue sends the signal",
	    got_signal == 1);
	mq_receive(q, buf, sizeof(buf), NULL);
	mq_send(q2, "again", 6, 0);
	usleep(100000);
	check("the registration ends with the signal", got_signal == 1);
	mq_receive(q, buf, sizeof(buf), NULL);
	check("mq_notify after the signal", mq_notify(q2, &sev) == 0);
	mq_close(q2);
	check("mq_close removes the registration", mq_notify(q, &sev) == 0 &&
	    mq_notify(q, NULL) == 0);

	/* Access, unlink and the default attributes. */
	check("mq_open with O_RDONLY", (q2 = mq_open(QNAME, O_RDONLY)) !=
	    (mqd_t)-1);
	errno = 0;
	check("mq_send on an O_RDONLY descriptor: EBADF",
	    mq_send(q2, "x", 1, 0) < 0 && errno == EBADF);
	mq_close(q2);
	check("mq_unlink", mq_unlink(QNAME) == 0);
	errno = 0;
	check("mq_open after mq_unlink: ENOENT",
	    mq_open(QNAME, O_RDWR) == (mqd_t)-1 && errno == ENOENT);
	check("an open descriptor of an unlinked queue still works",
	    mq_send(q, "still", 6, 0) == 0 &&
	    mq_receive(q, buf, sizeof(buf), NULL) == 6);
	check("mq_close", mq_close(q) == 0);
	errno = 0;
	check("mq_unlink of a queue that is not there: ENOENT",
	    mq_unlink(QNAME) < 0 && errno == ENOENT);

	umask(022);
	q = mq_open(QNAME2, O_RDWR | O_CREAT, 0666, NULL);
	check("mq_open with O_CREAT and no attributes", q != (mqd_t)-1 &&
	    mq_getattr(q, &attr) == 0 && attr.mq_maxmsg > 0 &&
	    attr.mq_msgsize > 0);
	check("fstat of a queue descriptor", fstat(q, &st) == 0 &&
	    S_ISCHR(st.st_mode));
	mq_close(q);
	mq_unlink(QNAME2);

	printf("%s\n", failures ? "FAILED" : "all checks passed");
	return failures != 0;
}
