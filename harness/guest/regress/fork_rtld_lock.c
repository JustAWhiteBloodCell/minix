/*
 * fork(2) in a process with threads must not give the child a lock of the
 * dynamic linker (rtld) that a different thread holds.
 *
 * Root cause that the check shows: rtld has one lock (_rtld_mutex). Lazy
 * binding and dl_iterate_phdr(3) hold it shared, dlopen(3) and the TLS
 * allocation of pthread_create(3) hold it exclusively. When a thread holds
 * the lock at the time of the fork, the child gets the lock in the held
 * state, but not the thread that releases it. The next exclusive use in the
 * child then waits for ever. This caused an intermittent hang of the
 * "fork in a process with threads" check of harness/guest/threads/pthread.c:
 * the other thread was in a lazy binding at the time of the fork.
 *
 * fork() must call __locked_fork() of rtld, which holds the lock
 * exclusively during the fork system call.
 *
 * The check holds the lock in a thread with a dl_iterate_phdr() callback
 * for 300 ms, and forks in the main thread during that time. The child
 * makes a thread, which needs the lock exclusively. If the child does not
 * finish in 5 seconds, it waits for the lock. rtld blocks the signals while
 * it waits for the lock, thus the parent kills the child with SIGKILL.
 */
#include <sys/wait.h>

#include <link.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static volatile int in_callback;
static int failures;

static int hold_lock(struct dl_phdr_info *info, size_t size, void *arg)
{
	(void)info; (void)size; (void)arg;
	in_callback = 1;
	usleep(300000);
	return 1;	/* stop after the first object */
}

static void *iterate(void *arg)
{
	(void)arg;
	dl_iterate_phdr(hold_lock, NULL);
	return NULL;
}

static void *nothing(void *arg)
{
	return arg;
}

static void check(const char *what, int ok)
{
	if (!ok) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

int main(void)
{
	pthread_t t, c;
	pid_t pid;
	int status, i;

	alarm(30);
	if (pthread_create(&t, NULL, iterate, NULL) != 0) {
		printf("FAIL: pthread_create\n");
		return 1;
	}
	while (!in_callback)
		usleep(1000);

	pid = fork();
	if (pid == 0) {
		if (pthread_create(&c, NULL, nothing, NULL) != 0)
			_exit(2);
		pthread_join(c, NULL);
		_exit(0);
	}
	check("fork", pid > 0);
	if (pid > 0) {
		for (i = 0; i < 500; i++) {
			if (waitpid(pid, &status, WNOHANG) == pid)
				break;
			usleep(10000);
		}
		check("the child does not wait for a lock of rtld that a "
		    "thread of the parent held at the fork", i < 500);
		if (i == 500) {
			kill(pid, SIGKILL);
			waitpid(pid, &status, 0);
		} else
			check("the child makes a thread",
			    WIFEXITED(status) && WEXITSTATUS(status) == 0);
	}
	pthread_join(t, NULL);
	return failures ? 1 : 0;
}
