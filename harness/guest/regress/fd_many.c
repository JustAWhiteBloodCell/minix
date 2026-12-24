/*
 * A process can have thousands of file descriptors, and all descriptor calls
 * work for a large descriptor: poll(2), select(2), kqueue(2), FD_CLOEXEC,
 * fork(2) and closefrom(3).
 *
 * Root cause: the descriptor table of a process in VFS had OPEN_MAX (255)
 * entries, the FD_CLOEXEC flags were an fd_set of 255 bits, the select(2)
 * slot of VFS had arrays of OPEN_MAX entries, poll(2) of libc used an fd_set
 * of FD_SETSIZE (255) bits, and closefrom(3) closed only the descriptors
 * below OPEN_MAX. FreeBSD and Linux give a process at least 1024
 * descriptors by default. VFS keeps the table in chunks that it allocates
 * when a process needs them.
 */
#include <sys/event.h>
#include <sys/param.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MANY		1000	/* descriptors below the soft limit */
#define HIGH		5000	/* a descriptor above the soft limit */

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d)\n", what, errno);
	failures++;
}

/* The child of exec: descriptor 'cloexec' must be closed and descriptor
 * 'keep' must be open.
 */
static int
exec_child(int cloexec, int keep)
{
	int r = 0;

	if (fcntl(cloexec, F_GETFD) != -1 || errno != EBADF) {
		printf("FAIL: FD_CLOEXEC descriptor %d is open after exec\n",
		    cloexec);
		r = 1;
	}
	if (fcntl(keep, F_GETFD) == -1) {
		printf("FAIL: descriptor %d is closed after exec\n", keep);
		r = 1;
	}
	return r;
}

int
main(int argc, char **argv)
{
	struct rlimit rl;
	struct pollfd pfd;
	struct kevent kev;
	struct timeval tv;
	struct timespec ts;
	fd_set *rd;
	char c;
	int p[2], fd, i, n, kq, status;
	pid_t pid;

	if (argc == 4 && strcmp(argv[1], "child") == 0)
		return exec_child(atoi(argv[2]), atoi(argv[3]));

	alarm(120);

	/* The default soft limit is at least 1024, as on FreeBSD and Linux. */
	if (getrlimit(RLIMIT_NOFILE, &rl) != 0)
		fail("getrlimit");
	else if (rl.rlim_cur < 1024 || rl.rlim_max < 8192) {
		printf("FAIL: RLIMIT_NOFILE is %lld/%lld\n",
		    (long long)rl.rlim_cur, (long long)rl.rlim_max);
		failures++;
	}
	if (sysconf(_SC_OPEN_MAX) < 1024)
		fail("sysconf(_SC_OPEN_MAX) is below 1024");
	/* Programs (and the tests of test7, test24 and test29) take OPEN_MAX
	 * as the default limit.
	 */
	if (sysconf(_SC_OPEN_MAX) != OPEN_MAX) {
		printf("FAIL: sysconf(_SC_OPEN_MAX) is %ld, OPEN_MAX is %d\n",
		    sysconf(_SC_OPEN_MAX), OPEN_MAX);
		failures++;
	}

	/* MANY descriptors in one process. */
	if (pipe(p) != 0) {
		fail("pipe");
		return 1;
	}
	for (n = 0; n < MANY; n++)
		if (dup(p[0]) < 0)
			break;
	if (n != MANY) {
		printf("FAIL: %d of %d descriptors (errno %d)\n", n, MANY,
		    errno);
		failures++;
	}

	/* A descriptor above the soft limit, after a larger soft limit. */
	rl.rlim_cur = rl.rlim_max;
	if (setrlimit(RLIMIT_NOFILE, &rl) != 0)
		fail("setrlimit to the hard limit");
	if (dup2(p[0], HIGH) != HIGH)
		fail("dup2 to a descriptor above 4096");
	if ((fd = fcntl(p[0], F_DUPFD, HIGH - 100)) != HIGH - 100)
		fail("F_DUPFD above 4096");
	if (fcntl(0, F_MAXFD) != HIGH)
		fail("F_MAXFD gives the highest open descriptor");
	if (dup2(p[0], (int)rl.rlim_max) != -1 || errno != EBADF)
		fail("dup2 to the hard limit gives EBADF");

	/* poll(2) and select(2) of the descriptor HIGH. */
	if (write(p[1], "x", 1) != 1)
		fail("write to the pipe");
	pfd.fd = HIGH;
	pfd.events = POLLIN;
	pfd.revents = 0;
	if (poll(&pfd, 1, 1000) != 1 || !(pfd.revents & POLLIN))
		fail("poll of a large descriptor");
	n = howmany(HIGH + 1, NFDBITS) * sizeof(fd_mask);
	if ((rd = calloc(1, n)) == NULL) {
		fail("calloc");
		return 1;
	}
	FD_SET(HIGH, rd);
	tv.tv_sec = 1;
	tv.tv_usec = 0;
	if (select(HIGH + 1, rd, NULL, NULL, &tv) != 1 || !FD_ISSET(HIGH, rd))
		fail("select of a large descriptor");

	/* kqueue(2) of a large descriptor. */
	if ((kq = kqueue()) < 0)
		fail("kqueue");
	else {
		EV_SET(&kev, HIGH, EVFILT_READ, EV_ADD, 0, 0, 0);
		ts.tv_sec = 1;
		ts.tv_nsec = 0;
		if (kevent(kq, &kev, 1, NULL, 0, NULL) != 0)
			fail("EV_ADD of a large descriptor");
		else if (kevent(kq, NULL, 0, &kev, 1, &ts) != 1 ||
		    (int)kev.ident != HIGH)
			fail("kevent of a large descriptor");
		close(kq);
	}
	if (read(p[0], &c, 1) != 1)
		fail("read of the pipe");

	/* fork(2) copies the large descriptors. */
	if ((pid = fork()) == 0)
		_exit(fcntl(HIGH, F_GETFD) == -1 ? 1 : 0);
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0)
		fail("fork copies a large descriptor");

	/* exec closes a large descriptor with FD_CLOEXEC, and keeps one
	 * without it.
	 */
	if (fcntl(HIGH, F_SETFD, FD_CLOEXEC) != 0 ||
	    fcntl(HIGH, F_GETFD) != FD_CLOEXEC)
		fail("FD_CLOEXEC of a large descriptor");
	if ((pid = fork()) == 0) {
		char a1[16], a2[16];

		snprintf(a1, sizeof(a1), "%d", HIGH);
		snprintf(a2, sizeof(a2), "%d", HIGH - 100);
		execl(argv[0], argv[0], "child", a1, a2, (char *)NULL);
		_exit(2);
	}
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0)
		fail("exec and FD_CLOEXEC of large descriptors");

	/* closefrom(3) closes all descriptors from its argument. */
	closefrom(3);
	if ((n = fcntl(0, F_MAXFD)) >= 3) {
		printf("FAIL: closefrom(3) left descriptor %d open\n", n);
		failures++;
	}

	/* A new process gets the table of a process that had many
	 * descriptors: all of them are free.
	 */
	if ((pid = fork()) == 0) {
		for (i = 3; i < HIGH + 1; i++)
			if (fcntl(i, F_GETFD) != -1)
				_exit(1);
		_exit(0);
	}
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0)
		fail("a new process has only its inherited descriptors");

	if (failures == 0)
		printf("PASS: many descriptors\n");
	return failures != 0;
}
