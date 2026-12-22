/*
 * PM drops the calls of the main thread of a process that ends its threads.
 *
 * Root cause: when a thread calls exit(2), or a signal ends a process with
 * threads, PM stops the main thread (PROC_STOPPED) and ends the other
 * threads first (GROUP_EXIT). The main thread gets the flag EXITING only
 * when the last thread is gone. A call that the main thread sent before PM
 * stopped it stays in the queue of PM. PM dropped such calls of processes
 * with EXITING only, thus it did the call for a stopped process. In
 * sigprocmask(2) an assertion of PM failed then, and the system stopped.
 *
 * In each child the main thread calls sigprocmask(2) all the time, and a
 * different thread ends the process: with _exit(2) or with a signal. Each
 * child must end with the correct status. If PM does the call, the node
 * panics: the check does not end.
 */
#include <sys/types.h>
#include <sys/resource.h>
#include <sys/wait.h>

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define CHILDREN	400
#define EXIT_STATUS	7
#define TIME_LIMIT	10	/* seconds, for each child */

static volatile int calls;

static void *
ender(void *arg)
{

	/*
	 * Let the main thread start its calls. With one CPU, a loop that does
	 * not give up the CPU runs until the end of its quantum.
	 */
	while (calls < 10)
		usleep(1);
	if (arg != NULL)
		*(volatile int *)NULL = 0;
	_exit(EXIT_STATUS);
}

static void
child(int use_signal)
{
	struct rlimit no_core = { 0, 0 };
	pthread_t t;
	sigset_t set;

	alarm(TIME_LIMIT);
	setrlimit(RLIMIT_CORE, &no_core);
	if (pthread_create(&t, NULL, ender, use_signal ? &t : NULL) != 0)
		_exit(1);
	for (;;) {
		sigprocmask(SIG_BLOCK, NULL, &set);
		calls++;
	}
}

int
main(void)
{
	pid_t pid;
	int i, status, use_signal, ok;

	for (i = 0; i < CHILDREN; i++) {
		use_signal = i % 8 == 0;
		if ((pid = fork()) < 0) {
			printf("FAIL: fork: %s\n", strerror(errno));
			return 1;
		}
		if (pid == 0)
			child(use_signal);
		if (waitpid(pid, &status, 0) != pid) {
			printf("FAIL: waitpid: %s\n", strerror(errno));
			return 1;
		}
		if (use_signal)
			ok = WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV;
		else
			ok = WIFEXITED(status) &&
			    WEXITSTATUS(status) == EXIT_STATUS;
		if (!ok) {
			printf("FAIL: child %d has the status 0x%x\n", i,
			    status);
			return 1;
		}
	}
	printf("PASS: %d processes ended during calls of the main thread\n",
	    CHILDREN);
	return 0;
}
