/*
 * execve(2) in a process with threads (POSIX): the other threads end, and
 * the new program runs in the process with one thread. If the exec fails
 * because the executable is not there, the call gives the error and the
 * threads continue.
 *
 * PM first lets VFS check the executable. Then PM ends the threads, and
 * does the exec when the last thread is gone. A thread can wait in a VFS
 * call (a read of a pipe), in PM (a condition variable), or run.
 */
#include <sys/wait.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
static volatile unsigned long count;
static volatile int stop;
static int fds[2];
static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;

static void
check(int ok, const char *title)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static void *
spin(void *arg)
{
	while (!stop)
		count++;
	return NULL;
}

static void *
reader(void *arg)
{
	char c;

	read(fds[0], &c, 1);
	return NULL;
}

static void *
waiter(void *arg)
{
	pthread_mutex_lock(&mtx);
	for (;;)
		pthread_cond_wait(&cv, &mtx);
	return NULL;
}

int
main(int argc, char **argv)
{
	pthread_t t;
	unsigned long before;
	pid_t pid;
	int status, e;

	if (argc > 1 && strcmp(argv[1], "new") == 0) {
		/* The new program: the pipe of the old program is open. */
		return write(atoi(argv[2]), "x", 1) == 1 ? 7 : 1;
	}

	/* 1. A failed exec gives the error; the thread continues. */
	pthread_create(&t, NULL, spin, NULL);
	usleep(50000);
	execl("/nonexistent/program", "program", (char *)NULL);
	e = errno;
	before = count;
	usleep(50000);
	check(e == ENOENT && count > before, "a failed exec gives ENOENT, and "
	    "the other thread continues");
	stop = 1;
	pthread_join(t, NULL);
	stop = 0;

	/* 2. An exec ends the threads, also threads that wait. */
	fflush(stdout);
	if ((pid = fork()) == 0) {
		char fd[16];

		pipe(fds);
		snprintf(fd, sizeof(fd), "%d", fds[1]);
		pthread_create(&t, NULL, spin, NULL);
		pthread_create(&t, NULL, reader, NULL);
		pthread_create(&t, NULL, waiter, NULL);
		usleep(100000);
		execl(argv[0], argv[0], "new", fd, (char *)NULL);
		printf("exec: %s\n", strerror(errno));
		_exit(1);
	}
	alarm(20);
	check(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 7, "exec in a process with threads that "
	    "run, read a pipe and wait on a condition runs the new program");

	return failures != 0;
}
