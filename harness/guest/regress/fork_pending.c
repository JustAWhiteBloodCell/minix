/*
 * Check that signals and fork(2) do not disturb each other.
 *
 *   - The child of a fork(2) has no pending signals, also when its parent has
 *     blocked and pending signals.
 *   - A process that gets signals all the time during its forks gets the correct
 *     result of each fork(2), runs its handler, and can be killed during a fork.
 *   - A process with threads that fork can end during the forks.
 *
 * Root cause of the first failure: PM copied the slot of the parent with its set
 * of pending signals. The others check that PM keeps the signals of a process
 * until the process has the reply to its fork(2).
 */
#include <sys/mman.h>
#include <sys/wait.h>

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FORKS		300
#define KILLS		60
#define THREADS		3
#define MEGS		16
#define TIME_LIMIT	100	/* seconds */

static volatile sig_atomic_t handled;
static int fails;

static void
check(const char *what, int ok)
{
	printf("%s: %s\n", ok ? "ok" : "FAIL", what);
	if (!ok)
		fails++;
}

static void
on_signal(int sig)
{
	(void)sig;
	handled++;
}

static int
wait_for(pid_t pid)
{
	int status;

	while (waitpid(pid, &status, 0) != pid)
		if (errno != EINTR)
			return -1;
	return status;
}

static void
pending(void)
{
	sigset_t set, old;
	pid_t pid;
	int status;

	(void)sigemptyset(&set);
	(void)sigaddset(&set, SIGUSR1);
	(void)sigprocmask(SIG_BLOCK, &set, &old);
	(void)kill(getpid(), SIGUSR1);
	if ((pid = fork()) == 0) {
		(void)sigemptyset(&set);
		(void)sigpending(&set);
		_exit(sigismember(&set, SIGUSR1) ? 1 : 0);
	}
	status = wait_for(pid);
	check("the child has no pending signals", status == 0);
	(void)sigpending(&set);
	check("the parent keeps its pending signal", sigismember(&set, SIGUSR1));
	(void)sigprocmask(SIG_SETMASK, &old, NULL);
	check("the parent gets its pending signal", handled == 1);
}

/* Fork, and check that parent and child each see their own result. */
static int
forks(int n)
{
	pid_t me = getpid(), pid;
	int i;

	for (i = 0; i < n; i++) {
		pid = fork();
		if (pid == 0)
			_exit(getppid() == me && getpid() != me ? 0 : 1);
		if (pid < 0 || wait_for(pid) != 0)
			return 1;
	}
	return 0;
}

static void *
fork_thread(void *arg)
{
	(void)arg;
	for (;;)
		(void)forks(1);
	return NULL;
}

int
main(void)
{
	pthread_t thread;
	char *mem;
	pid_t pid, sender;
	int i, bad, status;

	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(TIME_LIMIT);
	(void)signal(SIGUSR1, on_signal);
	pending();

	/* Some memory makes the call to VM longer. */
	mem = mmap(NULL, MEGS << 20, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	if (mem == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	memset(mem, 1, MEGS << 20);

	pid = getpid();
	handled = 0;
	if ((sender = fork()) == 0) {
		alarm(TIME_LIMIT);
		while (getppid() == pid) {
			(void)kill(pid, SIGUSR1);
			usleep(100);
		}
		_exit(0);
	}
	bad = forks(FORKS);
	(void)kill(sender, SIGKILL);
	(void)wait_for(sender);
	check("fork(2) gives the correct results while signals come", !bad);
	check("the handler ran during the forks", handled > 0);

	bad = 0;
	for (i = 0; i < KILLS; i++) {
		if ((pid = fork()) == 0) {
			alarm(TIME_LIMIT);
			(void)forks(1000000);
			_exit(1);
		}
		usleep(2000 + i * 137);
		(void)kill(pid, SIGKILL);
		status = wait_for(pid);
		if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL)
			bad++;
	}
	check("a signal can end a process during a fork", !bad);

	bad = 0;
	for (i = 0; i < KILLS; i++) {
		if ((pid = fork()) == 0) {
			int j;

			alarm(TIME_LIMIT);
			for (j = 0; j < THREADS; j++)
				(void)pthread_create(&thread, NULL,
				    fork_thread, NULL);
			usleep(2000 + i * 137);
			_exit(7);
		}
		status = wait_for(pid);
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 7)
			bad++;
	}
	check("a process can end while its threads fork", !bad);
	return fails != 0;
}
