/*
 * A process that sends a signal to itself runs the handler before the call
 * returns, and continues with the same state.
 *
 * PM makes the signal frame while the process waits for the reply of kill(2) or
 * _lwp_kill(2), and sends the reply after that. PM does not stop the process,
 * and does not ask VFS to interrupt a call. The checks:
 *   - the handler ran one time when the call returns, and the call returns 0
 *   - the signal mask, errno and the floating point values are the same
 *   - a handler can send a signal to its process (a frame above a frame)
 *   - a handler runs on the alternate stack
 *   - a blocked signal waits for the change of the mask
 *   - pselect(2) returns EINTR for a signal that it lets through
 *   - threads that send signals to themselves at the same time run their
 *     handlers. sigreturn() of libc needs a message for each thread: with one
 *     message for the process, a thread gets the registers of a different
 *     thread, and the process crashes
 *   - all this is also correct while a different process sends signals. That
 *     process sends the next signal after this process has made progress:
 *     a kill(2) of a signal that is already pending costs much less than a
 *     caught signal, thus a sender that never pauses keeps a signal pending at
 *     the end of each handler, and this process runs only handlers
 *   - a process without space for the frame ends
 */
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/wait.h>

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ROUNDS		20000
#define THREADS		4
#define TIME_LIMIT	100	/* seconds */

static volatile sig_atomic_t usr1, usr2, on_alt, nested_early;
static char *alt;
static int fails;
static volatile long *progress;	/* rounds(), shared with the sender */

static __thread volatile sig_atomic_t thread_handled;

static void
check(const char *what, int ok)
{
	if (ok)
		printf("ok: %s\n", what);
	else {
		printf("FAIL: %s\n", what);
		fails++;
	}
}

static void
on_usr1(int sig)
{
	volatile double x = sig;
	char here;

	x = x * 3.5 + 1;	/* use the floating point registers */
	on_alt = alt != NULL && &here >= alt && &here < alt + SIGSTKSZ;
	errno = E2BIG;
	usr1++;
}

static void
on_usr2(int sig)
{
	int before = usr1;

	(void)sig;
	usr2++;
	if (kill(getpid(), SIGUSR1) != 0 || usr1 != before + 1)
		nested_early++;
}

static void
on_thread(int sig)
{
	(void)sig;
	thread_handled++;
}

static void
on_other(int sig)
{
	(void)sig;
}

static void
handle(int sig, void (*f)(int), int flags)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = f;
	sa.sa_flags = flags;
	sigemptyset(&sa.sa_mask);
	sigaction(sig, &sa, NULL);
}

/* Send ROUNDS signals. Return the number of incorrect results. */
static int
rounds(void)
{
	sigset_t before, after;
	double a = 1.25, b = 0;
	int i, n, bad = 0;

	sigprocmask(SIG_BLOCK, NULL, &before);
	for (i = 0; i < ROUNDS; i++) {
		n = usr1;
		b += a;
		if (kill(getpid(), SIGUSR1) != 0 || usr1 != n + 1)
			bad++;
		(*progress)++;
	}
	sigprocmask(SIG_BLOCK, NULL, &after);
	if (b != ROUNDS * 1.25 || memcmp(&before, &after, sizeof(before)) != 0)
		bad++;
	return bad;
}

static void *
thread(void *arg)
{
	long bad = 0;
	int i;

	(void)arg;
	for (i = 0; i < ROUNDS / 4; i++)
		if (pthread_kill(pthread_self(), SIGHUP) != 0 ||
		    thread_handled != i + 1)
			bad++;
	return (void *)bad;
}

int
main(void)
{
	pthread_t threads[THREADS];
	struct timespec ts = { 5, 0 };
	stack_t ss;
	sigset_t set, none;
	pid_t pid, parent = getpid();
	void *ret;
	long bad = 0;
	int i, n, r, status;

	alarm(TIME_LIMIT);
	setvbuf(stdout, NULL, _IONBF, 0);
	progress = mmap(NULL, sizeof(*progress), PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_SHARED, -1, 0);
	if (progress == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	handle(SIGUSR1, on_usr1, 0);
	handle(SIGUSR2, on_usr2, 0);
	handle(SIGHUP, on_thread, 0);
	handle(SIGINT, on_other, 0);

	check("the handler runs before kill(2) returns", rounds() == 0);
	for (i = 0; i < 1000; i++)
		if (kill(getpid(), SIGUSR2) != 0)
			nested_early++;
	check("a handler sends a signal to its process",
	    usr2 == 1000 && nested_early == 0);

	alt = malloc(SIGSTKSZ);
	memset(&ss, 0, sizeof(ss));
	ss.ss_sp = alt;
	ss.ss_size = SIGSTKSZ;
	sigaltstack(&ss, NULL);
	handle(SIGUSR1, on_usr1, SA_ONSTACK);
	r = kill(getpid(), SIGUSR1);
	check("the handler runs on the alternate stack", r == 0 && on_alt);
	handle(SIGUSR1, on_usr1, 0);

	sigemptyset(&none);
	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	sigprocmask(SIG_BLOCK, &set, NULL);
	n = usr1;
	kill(getpid(), SIGUSR1);
	r = usr1 == n;
	sigprocmask(SIG_UNBLOCK, &set, NULL);
	check("a blocked signal waits for the mask", r && usr1 == n + 1);

	sigprocmask(SIG_BLOCK, &set, NULL);
	kill(getpid(), SIGUSR1);
	errno = 0;
	r = pselect(0, NULL, NULL, NULL, &ts, &none);
	check("pselect(2) lets the signal through and gives EINTR",
	    r == -1 && errno == EINTR && usr1 == n + 2);
	sigprocmask(SIG_UNBLOCK, &set, NULL);

	for (i = 0; i < THREADS; i++)
		if (pthread_create(&threads[i], NULL, thread, NULL) != 0)
			bad++;
	for (i = 0; i < THREADS; i++) {
		pthread_join(threads[i], &ret);
		bad += (long)ret;
	}
	check("threads send signals to themselves", bad == 0);

	if ((pid = fork()) == 0) {
		alarm(TIME_LIMIT);
		long seen = -1;

		for (;;) {
			if (*progress == seen)
				continue;
			seen = *progress;
			if (kill(parent, SIGINT) != 0)
				break;
		}
		_exit(0);
	}
	r = rounds();
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	check("the same while a different process sends signals", r == 0);

	if ((pid = fork()) == 0) {
		ss.ss_sp = mmap(NULL, SIGSTKSZ, PROT_NONE,
		    MAP_ANON | MAP_PRIVATE, -1, 0);
		sigaltstack(&ss, NULL);
		handle(SIGUSR1, on_usr1, SA_ONSTACK);
		kill(getpid(), SIGUSR1);
		_exit(0);
	}
	waitpid(pid, &status, 0);
	check("a process without space for the frame ends",
	    WIFSIGNALED(status));

	return fails != 0;
}
