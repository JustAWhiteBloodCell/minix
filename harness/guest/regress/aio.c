/*
 * Check POSIX asynchronous I/O: aio_read(2), aio_write(2), aio_error(2),
 * aio_return(2), aio_suspend(2), aio_cancel(2), aio_fsync(2) and
 * lio_listio(3). Worker threads of libc do the jobs.
 */
#include <sys/wait.h>

#include <aio.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int failures;
static volatile sig_atomic_t got_usr1, got_usr2;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	if (!ok)
		failures++;
}

static void on_signal(int sig)
{
	if (sig == SIGUSR1)
		got_usr1++;
	else
		got_usr2++;
}

static void setup(struct aiocb *cb, int fd, void *buf, size_t n, off_t off)
{
	memset(cb, 0, sizeof(*cb));
	cb->aio_fildes = fd;
	cb->aio_buf = buf;
	cb->aio_nbytes = n;
	cb->aio_offset = off;
}

/* Wait for 'cb'; give its result. */
static ssize_t finish(struct aiocb *cb)
{
	const struct aiocb *list[1] = { cb };

	while (aio_error(cb) == EINPROGRESS)
		aio_suspend(list, 1, NULL);
	return aio_return(cb);
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(void)
{
	char path[] = "/tmp/aio.XXXXXX", buf[64], big[8][16];
	struct aiocb cb, cb2, pipes[8], *lio[3];
	const struct aiocb *list[2];
	struct sigaction sa;
	struct sigevent sev;
	struct timespec ts;
	int fd, fds[2], i, r, ok, status;
	double t;
	pid_t pid;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigaction(SIGUSR1, &sa, NULL);
	sigaction(SIGUSR2, &sa, NULL);

	if ((fd = mkstemp(path)) < 0) {
		printf("FAIL  mkstemp: %s\n", strerror(errno));
		return 1;
	}
	unlink(path);

	/* Write and read at offsets. */
	setup(&cb, fd, "0123456789", 10, 0);
	check("aio_write", aio_write(&cb) == 0);
	check("aio_return of aio_write gives the count", finish(&cb) == 10);
	errno = 0;
	check("a second aio_return: EINVAL",
	    aio_return(&cb) == -1 && errno == EINVAL);
	setup(&cb, fd, buf, 4, 3);
	memset(buf, 0, sizeof(buf));
	check("aio_read at an offset", aio_read(&cb) == 0 &&
	    finish(&cb) == 4 && memcmp(buf, "3456", 4) == 0);
	check("the jobs do not change the file offset",
	    lseek(fd, 0, SEEK_CUR) == 0);
	setup(&cb, fd, NULL, 0, 0);
	check("aio_fsync", aio_fsync(O_SYNC, &cb) == 0 && finish(&cb) == 0);

	/* Errors. */
	setup(&cb, 999, buf, 4, 0);
	errno = 0;
	check("aio_read of a bad descriptor: EBADF",
	    aio_read(&cb) == -1 && errno == EBADF);
	setup(&cb, fd, buf, 4, -1);
	errno = 0;
	check("aio_read with a negative offset: EINVAL",
	    aio_read(&cb) == -1 && errno == EINVAL);
	setup(&cb, fd, (void *)16, 4, 0);
	errno = EDOM;
	r = aio_read(&cb);
	{
		const struct aiocb *one[1] = { &cb };

		while (aio_error(&cb) == EINPROGRESS)
			aio_suspend(one, 1, NULL);
	}
	check("a job that fails does not change errno of the caller",
	    r == 0 && errno == EDOM);
	check("aio_error gives the error of the job",
	    aio_error(&cb) == EFAULT && aio_return(&cb) == -1);

	/* Waits. */
	pipe(fds);
	setup(&cb, fds[0], buf, sizeof(buf), 0);
	check("aio_read of an empty pipe", aio_read(&cb) == 0);
	check("aio_error: EINPROGRESS", aio_error(&cb) == EINPROGRESS);
	list[0] = &cb;
	list[1] = NULL;
	ts.tv_sec = 0;
	ts.tv_nsec = 300000000;
	t = now();
	errno = 0;
	r = aio_suspend(list, 2, &ts);
	t = now() - t;
	check("aio_suspend with a time-out: EAGAIN after the time",
	    r == -1 && errno == EAGAIN && t >= 0.25 && t < 3);
	setup(&cb2, fds[1], "pipe", 5, 0);
	check("aio_write to the pipe while the read waits",
	    aio_write(&cb2) == 0 && finish(&cb2) == 5);
	check("the read gets the data", finish(&cb) == 5 &&
	    strcmp(buf, "pipe") == 0);

	/* A signal interrupts aio_suspend. */
	setup(&cb, fds[0], buf, sizeof(buf), 0);
	aio_read(&cb);
	got_usr1 = 0;
	pid = fork();
	if (pid == 0) {
		usleep(200000);
		kill(getppid(), SIGUSR1);
		_exit(0);
	}
	errno = 0;
	list[0] = &cb;
	r = aio_suspend(list, 1, NULL);
	waitpid(pid, &status, 0);
	check("a signal interrupts aio_suspend: EINTR",
	    r == -1 && errno == EINTR && got_usr1 == 1);

	/* aio_cancel: the read above and seven more reads keep the eight
	 * workers busy; the last read waits in the queue.
	 */
	for (i = 0; i < 8; i++) {
		setup(&pipes[i], fds[0], big[i], 16, 0);
		aio_read(&pipes[i]);
	}
	usleep(200000);
	r = aio_cancel(fds[0], &pipes[7]);
	check("aio_cancel of a job in the queue: AIO_CANCELED",
	    r == AIO_CANCELED && aio_error(&pipes[7]) == ECANCELED &&
	    aio_return(&pipes[7]) == -1);
	check("aio_cancel of the busy jobs: AIO_NOTCANCELED",
	    aio_cancel(fds[0], NULL) == AIO_NOTCANCELED);
	for (i = 0; i < 8; i++)
		write(fds[1], "x", 1);
	ok = finish(&cb) == 1;
	for (i = 0; i < 7; i++)
		ok &= finish(&pipes[i]) == 1;
	check("the busy reads end with the data", ok);
	check("aio_cancel when the jobs are done: AIO_ALLDONE",
	    aio_cancel(fds[0], NULL) == AIO_ALLDONE);

	/* Notification with a signal. */
	got_usr1 = 0;
	setup(&cb, fd, buf, 2, 0);
	cb.aio_sigevent.sigev_notify = SIGEV_SIGNAL;
	cb.aio_sigevent.sigev_signo = SIGUSR1;
	aio_read(&cb);
	finish(&cb);
	for (i = 0; i < 100 && got_usr1 == 0; i++)
		usleep(10000);
	check("SIGEV_SIGNAL sends the signal at the end of the job",
	    got_usr1 == 1);
	setup(&cb, fd, buf, 2, 0);
	cb.aio_sigevent.sigev_notify = SIGEV_THREAD;
	errno = 0;
	check("SIGEV_THREAD: EINVAL", aio_read(&cb) == -1 && errno == EINVAL);

	/* lio_listio. */
	setup(&cb, fd, buf, 3, 0);
	cb.aio_lio_opcode = LIO_READ;
	setup(&cb2, fd, "xyz", 3, 20);
	cb2.aio_lio_opcode = LIO_WRITE;
	lio[0] = &cb;
	lio[1] = NULL;
	lio[2] = &cb2;
	memset(buf, 0, sizeof(buf));
	check("lio_listio with LIO_WAIT",
	    lio_listio(LIO_WAIT, lio, 3, NULL) == 0 &&
	    aio_error(&cb) == 0 && aio_return(&cb) == 3 &&
	    memcmp(buf, "012", 3) == 0 && aio_return(&cb2) == 3 &&
	    pread(fd, buf, 3, 20) == 3 && memcmp(buf, "xyz", 3) == 0);
	got_usr2 = 0;
	memset(&sev, 0, sizeof(sev));
	sev.sigev_notify = SIGEV_SIGNAL;
	sev.sigev_signo = SIGUSR2;
	setup(&cb, fd, buf, 3, 0);
	cb.aio_lio_opcode = LIO_READ;
	lio[0] = &cb;
	lio[1] = NULL;
	lio[2] = NULL;
	r = lio_listio(LIO_NOWAIT, lio, 3, &sev);
	finish(&cb);
	for (i = 0; i < 100 && got_usr2 == 0; i++)
		usleep(10000);
	check("lio_listio with LIO_NOWAIT sends the signal",
	    r == 0 && got_usr2 == 1);

	/* The child of fork has no jobs, and can use AIO. */
	setup(&cb, fds[0], buf, sizeof(buf), 0);
	aio_read(&cb);
	pid = fork();
	if (pid == 0) {
		struct aiocb c;

		setup(&c, fd, buf, 2, 0);
		_exit(aio_read(&c) != 0 || finish(&c) != 2);
	}
	waitpid(pid, &status, 0);
	check("the child of fork uses AIO",
	    WIFEXITED(status) && WEXITSTATUS(status) == 0);
	write(fds[1], "y", 1);
	check("the job of the parent ends in the parent", finish(&cb) == 1);

	printf("%s\n", failures ? "FAILED" : "all checks passed");
	return failures != 0;
}
