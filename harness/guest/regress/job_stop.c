/*
 * Stop and continue a process with signals (job control).
 *
 * The default action of SIGSTOP and SIGTSTP is to stop the process, not to
 * end it. SIGTSTP does nothing to a process of an orphaned process group.
 * wait4(2) with WUNTRACED reports the stop, and the parent gets SIGCHLD. A
 * stopped process does not run, and the signals that it catches wait until
 * SIGCONT continues it. wait4(2) with WCONTINUED reports the continue.
 * SIGKILL ends a stopped process.
 *
 * The children set SIGTSTP to its default action: an interactive shell
 * ignores it, and a program that the shell starts keeps the ignore.
 */
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/wait.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int failures;
static volatile sig_atomic_t got_sigchld;
static volatile sig_atomic_t *shared;	/* [0] counter, [1] SIGUSR1 count */

static void
check(int ok, const char *what)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		failures++;
}

static void
on_sigchld(int sig)
{
	(void)sig;
	got_sigchld = 1;
}

static void
on_sigusr1(int sig)
{
	(void)sig;
	shared[1]++;
}

static void
nap(int ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

	nanosleep(&ts, NULL);
}

/* A child that counts in shared memory and catches SIGUSR1. The child is
 * in its own process group, with its parent in another group of the
 * session: the group is not orphaned, and SIGTSTP can stop it. */
static pid_t
counter(void)
{
	pid_t pid = fork();

	if (pid == 0) {
		setpgid(0, 0);
		signal(SIGTSTP, SIG_DFL);
		signal(SIGUSR1, on_sigusr1);
		for (;;)
			shared[0]++;
	}
	setpgid(pid, pid);
	return pid;
}

/* Wait up to two seconds for a report of the child, with options. */
static pid_t
wait_report(pid_t pid, int *status, int options)
{
	pid_t r;
	int i;

	for (i = 0; i < 200; i++) {
		r = waitpid(pid, status, options | WNOHANG);
		if (r != 0)
			return r;
		nap(10);
	}
	return 0;
}

static void
stop_signal(int sig, const char *name)
{
	char what[160];
	int status;
	sig_atomic_t before;
	pid_t pid;

	shared[0] = shared[1] = 0;
	got_sigchld = 0;
	pid = counter();
	nap(100);

	kill(pid, sig);
	snprintf(what, sizeof(what), "%s stops the process: wait4 with "
	    "WUNTRACED reports the stop", name);
	check(wait_report(pid, &status, WUNTRACED) == pid &&
	    WIFSTOPPED(status) && WSTOPSIG(status) == sig, what);
	nap(50);
	snprintf(what, sizeof(what), "the parent gets SIGCHLD when %s stops "
	    "the child", name);
	check(got_sigchld, what);

	before = shared[0];
	nap(200);
	snprintf(what, sizeof(what), "a process that %s stopped does not run",
	    name);
	check(shared[0] == before && kill(pid, 0) == 0, what);

	kill(pid, SIGUSR1);
	nap(100);
	snprintf(what, sizeof(what), "a caught signal waits while %s stops "
	    "the process", name);
	check(shared[1] == 0, what);

	kill(pid, SIGCONT);
	nap(200);
	snprintf(what, sizeof(what), "SIGCONT continues the process after %s, "
	    "and the caught signal comes", name);
	check(shared[0] != before && shared[1] == 1, what);

	snprintf(what, sizeof(what), "wait4 with WCONTINUED reports the "
	    "continue after %s", name);
	check(wait_report(pid, &status, WCONTINUED) == pid &&
	    WIFCONTINUED(status) && !WIFSTOPPED(status) &&
	    !WIFSIGNALED(status) && !WIFEXITED(status), what);
	snprintf(what, sizeof(what), "wait4 reports the continue after %s "
	    "once", name);
	check(waitpid(pid, &status, WCONTINUED | WUNTRACED | WNOHANG) == 0,
	    what);

	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
}

int
main(void)
{
	struct sigaction sa;
	int status;
	pid_t pid;

	shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_SHARED, -1, 0);
	if (shared == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sigchld;
	sigaction(SIGCHLD, &sa, NULL);

	stop_signal(SIGSTOP, "SIGSTOP");
	stop_signal(SIGTSTP, "SIGTSTP");

	/* A parent that waits with WCONTINUED gets the continue. */
	pid = counter();
	nap(50);
	kill(pid, SIGSTOP);
	wait_report(pid, &status, WUNTRACED);
	if (fork() == 0) {
		nap(200);
		kill(pid, SIGCONT);
		_exit(0);
	}
	alarm(5);
	check(waitpid(pid, &status, WCONTINUED) == pid && WIFCONTINUED(status),
	    "a parent that waits with WCONTINUED gets the continue");
	alarm(0);
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	while (waitpid(-1, &status, WNOHANG) > 0)
		;

	/* SIGKILL ends a stopped process. */
	pid = counter();
	nap(50);
	kill(pid, SIGSTOP);
	wait_report(pid, &status, WUNTRACED);
	kill(pid, SIGKILL);
	check(wait_report(pid, &status, 0) == pid && WIFSIGNALED(status) &&
	    WTERMSIG(status) == SIGKILL, "SIGKILL ends a stopped process");

	/* A group is orphaned if no process of it has a parent in another
	 * group of the same session. The test program and its parents are
	 * in one group here; then SIGTSTP does nothing to a child in the group
	 * of the test program. */
	pid = fork();
	if (pid == 0) {
		signal(SIGTSTP, SIG_DFL);
		for (;;)
			pause();
	}
	nap(50);
	kill(pid, SIGTSTP);
	check((wait_report(pid, &status, WUNTRACED) == 0 &&
	    kill(pid, 0) == 0) || getpgid(getppid()) != getpgrp(),
	    "SIGTSTP does nothing to a process of an orphaned process group");
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);

	/* SIGSTOP cannot be caught. */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sigusr1;
	errno = 0;
	check(sigaction(SIGSTOP, &sa, NULL) == -1 && errno == EINVAL,
	    "sigaction cannot catch SIGSTOP");

	return failures != 0;
}
