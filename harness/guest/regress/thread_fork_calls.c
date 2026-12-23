/*
 * System calls of threads while a different thread forks:
 * 'thread_fork_calls SECONDS'. Each call has this time.
 *
 * A fork makes the pages of the process read-only, until a write copies them.
 * The stacks of all its threads are such pages. The kernel and VFS write the
 * results of a call to the stack of the thread. If the page is read-only, they
 * ask VM to make it writable, and write again. Two things can go wrong:
 *
 * - The process forks again before the second write. The page is then read-only
 *   again, although VM said that it is good. If the kernel does not ask again,
 *   it takes the address for a bad one: the process gets SIGSEGV for a correct
 *   call. If VFS does not ask again, the call fails with EFAULT.
 * - The main thread of VFS cannot wait for VM. It ends a select(2) or poll(2)
 *   at the time-out. If it does not give the copy to a worker thread, the call
 *   fails with EFAULT.
 *
 * Each test has a process of its own, because the first error is a signal.
 */
#include <sys/select.h>
#include <sys/wait.h>

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define THREADS	6

static volatile int stop, failed;
static int fds[2];		/* a pipe without data */
static const struct call *call;

static int
do_getppid(void)
{
	return getppid() > 0 ? 0 : -1;
}

static int
do_nanosleep(void)
{
	struct timespec ts = { 0, 1000000 };

	return nanosleep(&ts, NULL);
}

static int
do_read(void)
{
	char c;
	ssize_t r = read(fds[0], &c, 1);

	return r == -1 && errno == EAGAIN ? 0 : -1;
}

static int
select_for(int usec)
{
	struct timeval tv = { 0, usec };
	fd_set set;

	FD_ZERO(&set);
	FD_SET(fds[0], &set);
	return select(fds[0] + 1, &set, NULL, NULL, &tv);
}

static int
do_select_now(void)
{
	return select_for(0);
}

static int
do_select_wait(void)
{
	return select_for(1000);
}

static int
do_poll_wait(void)
{
	struct pollfd pfd = { .fd = fds[0], .events = POLLIN };

	return poll(&pfd, 1, 1);
}

/* Each function returns 0 for the correct result. */
static const struct call {
	const char *name;
	int (*func)(void);
} calls[] = {
	{ "getppid", do_getppid },
	{ "nanosleep", do_nanosleep },
	{ "read", do_read },
	{ "select without a wait", do_select_now },
	{ "select with a time-out", do_select_wait },
	{ "poll with a time-out", do_poll_wait },
};

static void *
caller(void *arg)
{
	long n;
	int r;

	for (n = 0; !stop && !failed; n++)
		if ((r = call->func()) != 0) {
			printf("FAIL: %s: result %d after %ld calls: %s\n",
			    call->name, r, n, strerror(errno));
			failed = 1;
		}
	return NULL;
}

static int
test_call(int seconds)
{
	pthread_t thread[THREADS];
	int i, status, forks = 0;
	time_t end;
	pid_t pid;

	alarm(seconds + 20);
	for (i = 0; i < THREADS; i++)
		if (pthread_create(&thread[i], NULL, caller, NULL))
			errx(1, "pthread_create");
	end = time(NULL) + seconds;
	while (time(NULL) < end && !failed) {
		if ((pid = fork()) == -1)
			err(1, "fork");
		if (pid == 0)
			_exit(0);
		if (waitpid(pid, &status, 0) != pid || status != 0) {
			printf("FAIL: a child has status 0x%x\n", status);
			failed = 1;
		}
		forks++;
	}
	stop = 1;
	for (i = 0; i < THREADS; i++)
		pthread_join(thread[i], NULL);
	printf("%s: %d forks\n", call->name, forks);
	return failed;
}

int
main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 3, failures = 0, status;
	pid_t pid;

	setvbuf(stdout, NULL, _IONBF, 0);
	if (pipe(fds) != 0 || fcntl(fds[0], F_SETFL, O_NONBLOCK) != 0)
		err(1, "pipe");
	for (call = calls; call < calls + sizeof(calls) / sizeof(calls[0]);
	    call++) {
		if ((pid = fork()) == -1)
			err(1, "fork");
		if (pid == 0)
			_exit(test_call(seconds));
		if (waitpid(pid, &status, 0) != pid || status != 0) {
			printf("FAIL: %s: status 0x%x\n", call->name, status);
			failures++;
		}
	}
	return failures != 0;
}
