/*
 * Stress check of VFS: many threads in several processes use the same
 * file descriptors at the same time, with calls on open files that VFS
 * runs in parallel on several CPUs.
 *
 * Each thread does random calls on random descriptors of its process:
 * pipe, socketpair, open, close, dup, dup2, fcntl, lseek, fstat, read,
 * write, select and poll. Thus a thread can close or replace a descriptor
 * while a different thread does a call on it, or waits for it in select
 * or poll. Now and then a thread forks a child that does calls on the
 * copied descriptors and exits.
 *
 * All descriptors are non-blocking, and select and poll wait at most
 * 10 ms, so no call waits for a long time. Errors such as EBADF are
 * correct results: the check looks only for these failures:
 *  - a call returns an error that it must not return;
 *  - a call or a thread does not end (the time limit of the harness);
 *  - VFS or a different server stops (the harness sees the node stop).
 * At the end, the check makes sure that files can be opened and closed.
 *
 * It found the race of select(2) and close(2) of a different thread: a
 * free filp stayed in a select slot, and VFS stopped in
 * select_cancel_filp() when an open used the filp again.
 *
 * Usage: vfs_race [SECONDS [PROCESSES [THREADS]]]
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NFD	48		/* descriptors 3 to NFD + 2 take part */
#define FD0	3

static volatile int stop;
static int in_child;		/* a forked child does not fork */
static int seconds = 30, nproc = 3, nthread = 6;
static char dir[64];

static void fail(const char *call, int e)
{
	printf("FAIL: process %d: %s: unexpected error %d (%s)\n",
	    (int)getpid(), call, e, strerror(e));
	fflush(stdout);
	_exit(1);
}

/* Fail if the error of a call that returned -1 is not one of the errors
 * that a race with a different thread can give.
 */
static void check(const char *call, int r)
{
	if (r != -1)
		return;
	switch (errno) {
	case EBADF:	/* a different thread closed the descriptor */
	case EAGAIN:	/* non-blocking */
	case EINTR:
	case EMFILE:	/* the table is full */
	case ENFILE:
	case ENOBUFS:	/* the socket driver has no buffers left */
	case ENOMEM:
	case EPIPE:	/* the other end is closed */
	case ESPIPE:	/* lseek on a pipe or a socket */
	case ENOTCONN:
	case ECONNRESET:
	case EINVAL:	/* a call on the wrong type of file */
	case ENOTSOCK:
		return;
	}
	fail(call, errno);
}

static int rnd(unsigned *seed, int n)
{
	return rand_r(seed) % n;
}

static int anyfd(unsigned *seed)
{
	return FD0 + rnd(seed, NFD);
}

/* Put a new descriptor at a random place, as a thread of a program that
 * opens and replaces files would.
 */
static void place(unsigned *seed, int fd)
{
	int to;

	if (fd < 0)
		return;
	(void)fcntl(fd, F_SETFL, O_NONBLOCK);
	to = anyfd(seed);
	if (fd != to) {
		check("dup2", dup2(fd, to));
		close(fd);
	}
}

static void one_call(unsigned *seed)
{
	char buf[64], path[96];
	struct pollfd pfd[4];
	struct timeval tv;
	struct stat st;
	fd_set rs, ws;
	int i, r, fd, sv[2];

	switch (rnd(seed, 13)) {
	case 0:
		r = pipe(sv);
		check("pipe", r);
		if (r == 0) {
			place(seed, sv[0]);
			place(seed, sv[1]);
		}
		break;
	case 1:
		r = socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
		check("socketpair", r);
		if (r == 0) {
			place(seed, sv[0]);
			place(seed, sv[1]);
		}
		break;
	case 2:
		snprintf(path, sizeof(path), "%s/f%d", dir, rnd(seed, 8));
		fd = open(path, O_RDWR | O_CREAT, 0600);
		check("open", fd);
		place(seed, fd);
		break;
	case 3:
	case 4:
		(void)close(anyfd(seed));
		break;
	case 5:
		fd = dup(anyfd(seed));
		check("dup", fd);
		place(seed, fd);
		break;
	case 6:
		check("fcntl", fcntl(anyfd(seed), F_GETFL));
		break;
	case 7:
		check("lseek", (int)lseek(anyfd(seed), 0, SEEK_SET));
		check("fstat", fstat(anyfd(seed), &st));
		break;
	case 8:
		check("read", (int)read(anyfd(seed), buf, sizeof(buf)));
		break;
	case 9:
		check("write", (int)write(anyfd(seed), buf, 1 + rnd(seed, 32)));
		break;
	case 10:
		FD_ZERO(&rs);
		FD_ZERO(&ws);
		for (i = 0; i < 4; i++) {
			FD_SET(anyfd(seed), &rs);
			FD_SET(anyfd(seed), &ws);
		}
		tv.tv_sec = 0;
		tv.tv_usec = rnd(seed, 10000);
		check("select", select(FD0 + NFD, &rs, &ws, NULL, &tv));
		break;
	case 11:
		for (i = 0; i < 4; i++) {
			pfd[i].fd = anyfd(seed);
			pfd[i].events = POLLIN | POLLOUT;
		}
		check("poll", poll(pfd, 4, rnd(seed, 10)));
		break;
	case 12:
		if (in_child || rnd(seed, 20) != 0)
			break;
		r = fork();
		check("fork", r);
		if (r == 0) {
			in_child = 1;
			for (i = 0; i < 200; i++)
				one_call(seed);
			_exit(0);
		}
		if (r > 0)
			(void)waitpid(r, NULL, 0);
		break;
	}
}

static void *thread(void *arg)
{
	unsigned seed = (unsigned)(uintptr_t)arg;

	while (!stop)
		one_call(&seed);
	return NULL;
}

static void stop_threads(int sig)
{
	(void)sig;
	stop = 1;
}

static int process(int n)
{
	pthread_t t[64];
	int i, fd;

	signal(SIGALRM, stop_threads);
	signal(SIGPIPE, SIG_IGN);
	alarm(seconds);
	for (i = 0; i < nthread; i++)
		if ((errno = pthread_create(&t[i], NULL, thread,
		    (void *)(uintptr_t)(n * 1000 + i + 1))) != 0)
			fail("pthread_create", errno);
	for (i = 0; i < nthread; i++)
		pthread_join(t[i], NULL);

	/* VFS must still open and close files. */
	for (i = 0; i < NFD + FD0; i++)
		if (i > 2)
			(void)close(i);
	for (i = 0; i < 100; i++) {
		if ((fd = open("/etc/passwd", O_RDONLY)) < 0)
			fail("open after the stress", errno);
		if (fd != FD0) {
			printf("FAIL: process %d: open after the stress gives "
			    "descriptor %d, not %d\n", (int)getpid(), fd, FD0);
			return 1;
		}
		close(fd);
	}
	return 0;
}

int main(int argc, char **argv)
{
	int i, status, failed = 0;
	pid_t pid;

	if (argc > 1) seconds = atoi(argv[1]);
	if (argc > 2) nproc = atoi(argv[2]);
	if (argc > 3) nthread = atoi(argv[3]);
	if (nthread > 64) nthread = 64;

	/* The random calls use descriptors 3 and up: close the descriptors
	 * that the program got from its parent (the harness agent).
	 */
	for (i = FD0; i < FD0 + NFD; i++)
		(void)close(i);

	snprintf(dir, sizeof(dir), "/tmp/vfs_race.%d", (int)getpid());
	if (mkdir(dir, 0700) != 0) {
		perror("mkdir");
		return 1;
	}
	for (i = 0; i < nproc; i++) {
		if ((pid = fork()) == 0)
			_exit(process(i));
		if (pid < 0) {
			perror("fork");
			return 1;
		}
	}
	while ((pid = wait(&status)) > 0)
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			printf("FAIL: worker %d ended with status 0x%x\n",
			    (int)pid, status);
			failed = 1;
		}
	for (i = 0; i < 8; i++) {
		char path[96];

		snprintf(path, sizeof(path), "%s/f%d", dir, i);
		(void)unlink(path);
	}
	(void)rmdir(dir);
	if (!failed)
		printf("ok: %d processes of %d threads for %d s\n", nproc,
		    nthread, seconds);
	return failed;
}
