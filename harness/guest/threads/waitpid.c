/*
 * Check wait4(2) in a thread that is not the main thread. The children
 * belong to the process: each thread can wait for them. PM must accept the
 * call from a thread slot, and an exiting child must wake the thread that
 * waits.
 */
#include <sys/wait.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	if (!ok)
		failures++;
}

/* The child exits with 7 after 'delay' seconds. */
static pid_t spawn(int delay)
{
	pid_t pid = fork();

	if (pid == 0) {
		if (delay)
			sleep(delay);
		_exit(7);
	}
	return pid;
}

static void *wait_exited(void *arg)
{
	pid_t pid = spawn(0), r;
	int status = 0;

	r = waitpid(pid, &status, 0);
	if (r < 0)
		printf("#   waitpid: %s\n", strerror(errno));
	return (void *) (long) (r == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 7);
}

static void *wait_running(void *arg)
{
	pid_t pid = spawn(1), r;
	int status = 0;

	if (waitpid(pid, &status, WNOHANG) != 0)
		return (void *) 0;
	r = waitpid(pid, &status, 0);	/* blocks until the child exits */
	return (void *) (long) (r == pid && WEXITSTATUS(status) == 7);
}

static pid_t main_child;

static void *wait_for_main_child(void *arg)
{
	int status = 0;

	return (void *) (long) (waitpid(main_child, &status, 0) ==
	    main_child && WEXITSTATUS(status) == 7);
}

static int run(void *(*fn)(void *))
{
	pthread_t t;
	void *res = NULL;

	if (pthread_create(&t, NULL, fn, NULL) != 0 ||
	    pthread_join(t, &res) != 0)
		return 0;
	return res == (void *) 1;
}

int main(void)
{
	check("a thread waits for a child that has exited",
	    run(wait_exited));
	check("a thread waits for a child that runs (WNOHANG, then block)",
	    run(wait_running));
	main_child = spawn(1);
	check("a thread waits for a child of the main thread",
	    run(wait_for_main_child));
	errno = 0;
	check("no children left: ECHILD",
	    waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
	return failures ? 1 : 0;
}
