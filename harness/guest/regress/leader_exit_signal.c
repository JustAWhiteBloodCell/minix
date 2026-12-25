/*
 * A caught signal does not start again a main thread that called
 * pthread_exit(3).
 *
 * While the other threads of the process run, PM keeps the main thread in
 * PM_THREAD_EXIT. Root cause: PM sent a signal for the process to that main
 * thread, as it did not block the signal. The signal ended the call with
 * EINTR, the handler ran on the main thread, and pthread_exit(3) aborted
 * the process ("thr_exit returned" for FreeBSD programs).
 *
 * The child installs a handler for SIGUSR1, makes a thread, and calls
 * pthread_exit(3) in the main thread. The thread sends SIGUSR1 to the
 * process many times. The handler must run only on the thread, and the
 * child must exit with status 0.
 */
#include <sys/types.h>
#include <sys/wait.h>

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SIGNALS	200

static pthread_t main_thread;
static volatile sig_atomic_t on_thread, on_main;

static void
handler(int signo)
{
	(void) signo;
	if (pthread_equal(pthread_self(), main_thread))
		on_main++;
	else
		on_thread++;
}

static void
nap(int ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

	nanosleep(&ts, NULL);
}

static void *
sender(void *arg)
{
	int i;

	(void) arg;
	nap(200);	/* the main thread is in pthread_exit(3) */
	for (i = 0; i < SIGNALS; i++) {
		kill(getpid(), SIGUSR1);
		if (i % 20 == 0)
			nap(1);
	}
	nap(100);
	if (on_main != 0) {
		printf("FAIL: the handler ran %d times on the main thread\n",
		    (int) on_main);
		_exit(2);
	}
	if (on_thread == 0) {
		printf("FAIL: the handler did not run\n");
		_exit(3);
	}
	_exit(0);
}

int
main(void)
{
	struct sigaction sa;
	pthread_t t;
	pid_t pid;
	int status;

	setvbuf(stdout, NULL, _IONBF, 0);
	alarm(60);
	if ((pid = fork()) == 0) {
		memset(&sa, 0, sizeof(sa));
		sa.sa_handler = handler;
		sigemptyset(&sa.sa_mask);
		sigaction(SIGUSR1, &sa, NULL);
		main_thread = pthread_self();
		if (pthread_create(&t, NULL, sender, NULL) != 0)
			_exit(4);
		pthread_exit(NULL);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid) {
		printf("FAIL: fork or waitpid\n");
		return 1;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		if (WIFSIGNALED(status))
			printf("FAIL: the child ended with signal %d\n",
			    WTERMSIG(status));
		else
			printf("FAIL: the child exited with status %d\n",
			    WEXITSTATUS(status));
		return 1;
	}
	printf("leader_exit_signal: PASS\n");
	return 0;
}
