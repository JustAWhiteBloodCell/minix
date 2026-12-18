/*
 * A process whose main thread called pthread_exit(3) is not stopped.
 *
 * While the other threads of the process run, PM keeps the main thread in
 * PM_THREAD_EXIT, with a flag on the leader slot. Job control keeps a flag
 * on the leader slot for a process that a stop signal stopped. If the two
 * flags have the same value, PM sees the process as stopped: a signal stays
 * pending, and wait4(2) with WUNTRACED can report a stop.
 *
 * The child makes a thread that sleeps, and its main thread calls
 * pthread_exit(3). SIGTERM must end the child, and wait4(2) with WUNTRACED
 * must not report a stop.
 */
#include <sys/types.h>
#include <sys/wait.h>

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

static int failures;

static void
check(int ok, const char *title)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static void
nap(int ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

	nanosleep(&ts, NULL);
}

static void *
sleeper(void *arg)
{
	(void)arg;
	for (;;)
		nap(1000);
	return NULL;
}

int
main(void)
{
	pthread_t t;
	pid_t pid, r;
	int status, i;

	pid = fork();
	if (pid == 0) {
		signal(SIGTERM, SIG_DFL);
		if (pthread_create(&t, NULL, sleeper, NULL) != 0)
			_exit(1);
		pthread_exit(NULL);
	}
	nap(300);

	r = waitpid(pid, &status, WUNTRACED | WNOHANG);
	check(r == 0, "wait4 with WUNTRACED does not report a stop of a "
	    "process whose main thread exited");

	kill(pid, SIGTERM);
	for (i = 0; i < 300; i++) {
		r = waitpid(pid, &status, WNOHANG);
		if (r != 0)
			break;
		nap(10);
	}
	check(r == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM,
	    "SIGTERM ends a process whose main thread exited");
	if (r != pid) {
		kill(pid, SIGKILL);
		waitpid(pid, &status, 0);
	}
	return failures != 0;
}
