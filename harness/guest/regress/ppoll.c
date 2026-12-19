/*
 * ppoll(2) is poll(2) with a timespec time limit and a signal mask for
 * the time of the call (POSIX.1-2024). OpenSSH uses it.
 *
 * Root cause of the check: libc did not have ppoll, thus programs that
 * use it did not compile. libc makes ppoll with pollts(2).
 *
 * The check shows the time limit, a descriptor that is ready, and the
 * signal mask: a blocked signal that is pending must interrupt the call
 * when the mask of the call does not block it.
 */
#include <sys/time.h>

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int failures;
static volatile sig_atomic_t caught;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d: %s)\n", what, errno, strerror(errno));
	failures++;
}

static void
handler(int sig)
{
	caught = sig;
}

int
main(void)
{
	struct timespec limit = { 0, 200000000 }, t0, t1;
	struct pollfd pfd;
	sigset_t block, empty;
	int fds[2], r;
	char c;
	double elapsed;

	alarm(30);
	if (pipe(fds) != 0) {
		fail("pipe");
		return 1;
	}
	pfd.fd = fds[0];
	pfd.events = POLLIN;

	/* Nothing to read: the call must wait for the time limit. */
	clock_gettime(CLOCK_MONOTONIC, &t0);
	r = ppoll(&pfd, 1, &limit, NULL);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	elapsed = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
	if (r != 0)
		fail("ppoll without data does not return 0");
	if (elapsed < 0.19) {
		printf("FAIL: ppoll returned after %.3f s, before the time "
		    "limit of 0.2 s\n", elapsed);
		failures++;
	}

	/* Data to read: the call must return 1 and POLLIN. */
	if (write(fds[1], "x", 1) != 1)
		fail("write");
	r = ppoll(&pfd, 1, &limit, NULL);
	if (r != 1 || (pfd.revents & POLLIN) == 0)
		fail("ppoll with data does not give POLLIN");

	/* A pending signal that the mask of the call does not block. */
	if (read(fds[0], &c, 1) != 1)
		fail("read");
	signal(SIGUSR1, handler);
	sigemptyset(&block);
	sigaddset(&block, SIGUSR1);
	sigprocmask(SIG_BLOCK, &block, NULL);
	kill(getpid(), SIGUSR1);
	if (caught)
		fail("the blocked signal arrived before ppoll");
	sigemptyset(&empty);
	limit.tv_sec = 5;
	r = ppoll(&pfd, 1, &limit, &empty);
	if (r != -1 || errno != EINTR)
		fail("ppoll with a pending signal does not fail with EINTR");
	if (caught != SIGUSR1)
		fail("the signal handler did not run in ppoll");

	/* An incorrect time limit. */
	limit.tv_sec = 0;
	limit.tv_nsec = 1000000000L;
	if (ppoll(&pfd, 1, &limit, NULL) != -1 || errno != EINVAL)
		fail("ppoll with tv_nsec 1000000000 does not fail with EINVAL");

	return failures != 0;
}
