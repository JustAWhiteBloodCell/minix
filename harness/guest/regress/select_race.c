/*
 * select_race: a select reply from a socket driver must not stop VFS while
 * a different select call is still starting.
 *
 * Root cause: do_select() puts the filp of each descriptor in the select
 * entry (se->filps) before it sends the select request for it. The request
 * sets filp_select_dev. Between the two steps, the worker thread can block:
 * get_filp() of a later descriptor waits for a vnode lock (for example the
 * lock of a pipe that a different process reads or writes), and
 * select_lock_filp() waits for the lock of the filp itself. If a socket
 * driver sends a select reply (SDEV_SEL2_REPLY) in that time, VFS calls
 * select_reply2(), which examines all select entries. For the socket filp
 * of the starting entry, filp_select_dev is still NO_DEV, and the assertion
 * "f->filp_select_dev != NO_DEV" stops VFS, and thus the system.
 *
 * On a real computer, ssh under a large TCP load caused it: sshd selects
 * on its socket and on pipes that its child process writes.
 *
 * The test makes the three conditions at the same time, for 15 seconds:
 *   - a process selects on a socket and a pipe (the socket has the lower
 *     descriptor, so its filp is in the entry first);
 *   - two processes write and read that pipe, so that its lock is busy;
 *   - two processes make select replies on a different socket pair.
 * Before the fix, VFS stops in a few seconds. After the fix, the test
 * writes "PASS" and exits with status 0.
 */
#include <sys/types.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <err.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RUN_SECONDS	15	/* less than the time limit of a check (20 s) */
#define NR_CHILDREN	4

static pid_t children[NR_CHILDREN];
static int nr_children;

static void
spawn(void (*fn)(void *), void *arg)
{
	pid_t pid;

	if ((pid = fork()) < 0)
		err(1, "fork");
	if (pid == 0) {
		alarm(RUN_SECONDS + 30);
		fn(arg);
		_exit(0);
	}
	children[nr_children++] = pid;
}

/* Write to the pipe in large pieces, so that its vnode lock is often busy. */
static void
pipe_writer(void *arg)
{
	static char buf[32768];
	int fd = *(int *)arg;

	for (;;)
		if (write(fd, buf, sizeof(buf)) < 0 && errno != EINTR)
			_exit(0);
}

static void
pipe_reader(void *arg)
{
	static char buf[32768];
	int fd = *(int *)arg;

	for (;;)
		if (read(fd, buf, sizeof(buf)) <= 0 && errno != EINTR)
			_exit(0);
}

/*
 * Block in select on one end of a socket pair, then read one byte: each
 * byte that the peer writes makes the socket driver send a select reply.
 */
static void
reply_maker(void *arg)
{
	int fd = *(int *)arg;
	fd_set rfds;
	char c;

	for (;;) {
		FD_ZERO(&rfds);
		FD_SET(fd, &rfds);
		if (select(fd + 1, &rfds, NULL, NULL, NULL) < 0 &&
		    errno != EINTR)
			_exit(0);
		if (read(fd, &c, 1) <= 0 && errno != EINTR)
			_exit(0);
	}
}

static void
reply_writer(void *arg)
{
	int fd = *(int *)arg;

	for (;;) {
		if (write(fd, "x", 1) < 0 && errno != EINTR)
			_exit(0);
		usleep(100);
	}
}

int
main(void)
{
	int sel[2], rep[2], pfd[2];
	struct timeval tv;
	fd_set rfds, wfds;
	time_t end;
	long rounds;
	int i, status, failed;

	alarm(RUN_SECONDS + 60);

	/* The socket to select on, then the pipe: the socket fd is lower. */
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sel) < 0)
		err(1, "socketpair");
	if (pipe(pfd) < 0)
		err(1, "pipe");
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, rep) < 0)
		err(1, "socketpair");
	if (sel[0] > pfd[0])
		errx(1, "the socket descriptor is not below the pipe");

	spawn(pipe_writer, &pfd[1]);
	spawn(pipe_reader, &pfd[0]);
	spawn(reply_maker, &rep[0]);
	spawn(reply_writer, &rep[1]);

	/*
	 * Select on the socket for writing and on the pipe for reading. The
	 * socket is always writable, so each call ends at once; the time-out
	 * only limits a call that does not see it.
	 */
	end = time(NULL) + RUN_SECONDS;
	for (rounds = 0; time(NULL) < end; rounds++) {
		FD_ZERO(&rfds);
		FD_ZERO(&wfds);
		FD_SET(sel[0], &wfds);
		FD_SET(sel[0], &rfds);
		FD_SET(pfd[0], &rfds);
		tv.tv_sec = 0;
		tv.tv_usec = 10000;
		if (select(pfd[0] + 1, &rfds, &wfds, NULL, &tv) < 0 &&
		    errno != EINTR)
			err(1, "select");
	}

	failed = 0;
	for (i = 0; i < nr_children; i++) {
		kill(children[i], SIGKILL);
		if (waitpid(children[i], &status, 0) != children[i]) {
			printf("FAIL: waitpid of child %d\n", i);
			failed = 1;
		}
	}

	if (failed)
		return 1;
	printf("PASS: %ld select calls\n", rounds);
	return 0;
}
