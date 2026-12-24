/*
 * sigqueue(2): a signal carries a value to a handler of SA_SIGINFO.
 *
 * The handler gets si_code SI_QUEUE, the pid and the real user ID of the
 * sender, and the value in si_value. A signal of kill(2) after it has the
 * code SI_USER and no value. The check sends from the process itself and
 * from a child process.
 *
 * Root cause: libc had no sigqueue(2) and sigqueueinfo(2), and PM and the
 * kernel did not carry a value with a signal: the siginfo_t of a handler
 * had no si_value.
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;

static volatile sig_atomic_t got;
static volatile int got_code;
static volatile pid_t got_pid;
static volatile uid_t got_uid;
static void *volatile got_value;

static void
fail(const char *what)
{
	printf("FAIL: %s\n", what);
	failures++;
}

static void
handler(int sig, siginfo_t *si, void *ctx)
{
	(void) ctx;
	got = sig;
	got_code = si->si_code;
	got_pid = si->si_pid;
	got_uid = si->si_uid;
	got_value = si->si_value.sival_ptr;
}

static void
expect(const char *what, int code, pid_t pid, void *value)
{
	char buf[200];

	if (got != SIGUSR1) {
		snprintf(buf, sizeof(buf), "%s: signal %d, not SIGUSR1",
		    what, (int) got);
		fail(buf);
		return;
	}
	if (got_code != code || got_pid != pid || got_uid != getuid() ||
	    got_value != value) {
		snprintf(buf, sizeof(buf), "%s: code %d pid %d uid %d value %p,"
		    " expected code %d pid %d uid %d value %p", what, got_code,
		    (int) got_pid, (int) got_uid, got_value, code, (int) pid,
		    (int) getuid(), value);
		fail(buf);
	}
}

int
main(void)
{
	struct sigaction sa;
	union sigval v;
	sigset_t set, old;
	pid_t child;
	int status;

	alarm(30);
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = handler;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGUSR1, &sa, NULL) != 0) {
		perror("sigaction");
		return 1;
	}

	/* To the process itself. */
	v.sival_ptr = (void *) 0x1234abcdL;
	got = 0;
	if (sigqueue(getpid(), SIGUSR1, v) != 0)
		fail("sigqueue to self");
	expect("sigqueue to self", SI_QUEUE, getpid(), v.sival_ptr);

	/* kill(2) after it gives no value. */
	got = 0;
	kill(getpid(), SIGUSR1);
	expect("kill after sigqueue", SI_USER, getpid(), NULL);

	/* From a child process, while the signal is blocked. */
	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	sigprocmask(SIG_BLOCK, &set, &old);
	got = 0;
	if ((child = fork()) == 0) {
		v.sival_int = 4711;
		_exit(sigqueue(getppid(), SIGUSR1, v) == 0 ? 0 : 1);
	}
	if (waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0)
		fail("sigqueue from a child");
	sigprocmask(SIG_SETMASK, &old, NULL);
	v.sival_ptr = NULL;
	v.sival_int = 4711;
	expect("sigqueue from a child", SI_QUEUE, child, v.sival_ptr);

	/* Errors as for kill(2). */
	if (sigqueue(getpid(), _NSIG, v) != -1 || errno != EINVAL)
		fail("sigqueue with a bad signal does not give EINVAL");
	if (sigqueue(getpid(), 0, v) != 0)
		fail("sigqueue with signal 0 to self");

	if (failures == 0)
		printf("ok\n");
	return failures != 0;
}
