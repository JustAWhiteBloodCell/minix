/*
 * Check pselect(2) and pollts(2). The call sets the signal mask while it
 * waits. A signal that the mask lets through must interrupt the call, also
 * when the signal comes before the call starts to wait: here the signal is
 * pending when the call sets the mask.
 */
#include <sys/select.h>

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int failures;
static volatile sig_atomic_t caught, alarmed;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static void on_usr1(int sig)
{
	caught++;
}

static void on_alarm(int sig)
{
	alarmed = 1;
}

static int usr1_blocked(void)
{
	sigset_t set;

	sigprocmask(SIG_BLOCK, NULL, &set);
	return sigismember(&set, SIGUSR1);
}

int
main(void)
{
	struct sigaction sa;
	struct timespec ts;
	struct pollfd pfd;
	sigset_t block, unblock;
	fd_set rd;
	int fd[2], r, e;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_usr1;
	sigaction(SIGUSR1, &sa, NULL);
	sa.sa_handler = on_alarm;
	sigaction(SIGALRM, &sa, NULL);

	sigemptyset(&block);
	sigaddset(&block, SIGUSR1);
	sigprocmask(SIG_BLOCK, &block, NULL);
	sigprocmask(SIG_BLOCK, NULL, &unblock);
	sigdelset(&unblock, SIGUSR1);

	/* The alarm ends a call that waits for the lost signal. */
	raise(SIGUSR1);
	alarm(3);
	r = pselect(0, NULL, NULL, NULL, NULL, &unblock);
	e = errno;
	alarm(0);
	check("a pending signal interrupts pselect",
	    r == -1 && e == EINTR && caught == 1 && !alarmed);
	check("pselect restores the signal mask", usr1_blocked());

	raise(SIGUSR1);
	alarm(3);
	r = pollts(NULL, 0, NULL, &unblock);
	e = errno;
	alarm(0);
	check("a pending signal interrupts pollts",
	    r == -1 && e == EINTR && caught == 2 && !alarmed);
	check("pollts restores the signal mask", usr1_blocked());

	/* A signal that came before, outside the call, does not interrupt a
	 * later call.
	 */
	sigprocmask(SIG_UNBLOCK, &block, NULL);
	raise(SIGUSR1);
	sigprocmask(SIG_BLOCK, &block, NULL);
	ts.tv_sec = 0;
	ts.tv_nsec = 200000000;
	r = pselect(0, NULL, NULL, NULL, &ts, &unblock);
	check("pselect times out after an earlier signal", r == 0);
	r = pollts(NULL, 0, &ts, &unblock);
	check("pollts times out after an earlier signal", r == 0);

	/* A signal while the call waits. */
	alarm(1);
	r = pselect(0, NULL, NULL, NULL, NULL, NULL);
	check("a signal interrupts pselect while it waits",
	    r == -1 && errno == EINTR && alarmed);

	pipe(fd);
	write(fd[1], "x", 1);
	FD_ZERO(&rd);
	FD_SET(fd[0], &rd);
	ts.tv_sec = 1;
	ts.tv_nsec = 0;
	check("pselect gives a ready descriptor",
	    pselect(fd[0] + 1, &rd, NULL, NULL, &ts, &unblock) == 1 &&
	    FD_ISSET(fd[0], &rd));
	pfd.fd = fd[0];
	pfd.events = POLLIN;
	check("pollts gives a ready descriptor",
	    pollts(&pfd, 1, &ts, NULL) == 1 && (pfd.revents & POLLIN));

	ts.tv_nsec = 1000000000;
	check("pselect with a bad time-out fails with EINVAL",
	    pselect(0, NULL, NULL, NULL, &ts, NULL) == -1 && errno == EINVAL);
	return failures != 0;
}
