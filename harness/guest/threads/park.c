/*
 * Check the PM calls under libpthread: _lwp_park(2), _lwp_unpark(2),
 * _lwp_unpark_all(2), _lwp_wakeup(2), _lwp_kill(2), _lwp_self(2),
 * _lwp_setname(2), _lwp_getname(2) and sched_yield(2).
 *
 * The program uses the _lwp calls directly, not libpthread, so that a
 * failure shows the call that is wrong. It prints one line for each check
 * and exits with status 0 only if all checks pass. Each check runs in a
 * child process, so that a check that hangs cannot stop the others.
 */
#include <sys/time.h>
#include <sys/tls.h>
#include <sys/wait.h>
#include <errno.h>
#include <lwp.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#define STACK_SIZE	(64 * 1024)
#define CHILD_SECONDS	10

static int failures;

/* State that the threads of one check share. */
static volatile lwpid_t main_lid, thread_lid, handler_lid;
static volatile int thread_ready, thread_result, thread_errno, thread_done;
static volatile int handler_calls;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	failures += !ok;
}

/* Start 'func(arg)' in a new thread. Return its ID, or 0 on failure. */
static lwpid_t start_thread(void (*func)(void *), void *arg)
{
	ucontext_t uc;
	struct tls_tcb *tcb;
	char *stack;
	lwpid_t lid;

	if ((stack = malloc(STACK_SIZE)) == NULL)
		return 0;
	if ((tcb = _rtld_tls_allocate()) == NULL)
		return 0;
	_lwp_makecontext(&uc, func, arg, tcb, stack, STACK_SIZE);
	if (_lwp_create(&uc, 0, &lid) != 0)
		return 0;
	return lid;
}

/* Wait until 'flag' is set or 'seconds' pass. Return the flag. */
static int wait_for(volatile int *flag, int seconds)
{
	int i;

	for (i = 0; i < seconds * 100 && !*flag; i++)
		usleep(10000);
	return *flag;
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* Park with a time-out of 'ms' milliseconds from now. */
static int park_ms(int ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (ms % 1000) * 1000000L;
	return _lwp_park(CLOCK_MONOTONIC, 0, &ts, 0, NULL, NULL);
}

/* Run 'func' in a child process. Return its exit status, or -1. */
static int in_child(int (*func)(void))
{
	pid_t pid;
	int status, i;

	if ((pid = fork()) == 0) {
		alarm(CHILD_SECONDS);
		_exit(func());
	}
	if (pid < 0)
		return -1;
	for (i = 0; i < (CHILD_SECONDS + 2) * 100; i++) {
		if (waitpid(pid, &status, WNOHANG) == pid)
			return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
		usleep(10000);
	}
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	return -1;
}

/* An unpark that comes before the park is kept: the park returns at once. */
static int unpark_first(void)
{
	lwpid_t self = _lwp_self();

	if (_lwp_unpark(self, NULL) != 0)
		return 1;
	if (_lwp_park(CLOCK_MONOTONIC, 0, NULL, 0, NULL, NULL) != -1 ||
	    errno != EALREADY)
		return 2;
	/* The mark is used once: the next park waits for the time-out. */
	if (park_ms(50) != -1 || errno != ETIMEDOUT)
		return 3;
	return 0;
}

/* A relative time-out ends the park after the time, not before. */
static int relative_timeout(void)
{
	double start = now();

	if (park_ms(300) != -1 || errno != ETIMEDOUT)
		return 1;
	if (now() - start < 0.29 || now() - start > 2.0)
		return 2;
	return 0;
}

/* An absolute time-out on CLOCK_REALTIME works, and a past time returns
 * at once.
 */
static int absolute_timeout(void)
{
	struct timespec ts;
	double start;

	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_nsec += 200000000L;
	if (ts.tv_nsec >= 1000000000L) {
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000L;
	}
	start = now();
	if (_lwp_park(CLOCK_REALTIME, TIMER_ABSTIME, &ts, 0, NULL, NULL) != -1 ||
	    errno != ETIMEDOUT)
		return 1;
	if (now() - start < 0.15 || now() - start > 2.0)
		return 2;

	ts.tv_sec -= 10;
	start = now();
	if (_lwp_park(CLOCK_REALTIME, TIMER_ABSTIME, &ts, 0, NULL, NULL) != -1 ||
	    errno != ETIMEDOUT)
		return 3;
	if (now() - start > 0.1)
		return 4;
	return 0;
}

static void park_thread(void *arg)
{
	thread_lid = _lwp_self();
	thread_ready = 1;
	thread_result = _lwp_park(CLOCK_MONOTONIC, 0, NULL, 0, NULL, NULL);
	thread_errno = errno;
	thread_done = 1;
	_lwp_exit();
}

/* A parked thread continues after an unpark from another thread. */
static int unpark_other(void)
{
	lwpid_t lid;

	if ((lid = start_thread(park_thread, NULL)) == 0)
		return 1;
	if (!wait_for(&thread_ready, 5))
		return 2;
	usleep(100000);		/* let the thread park */
	if (thread_done)
		return 3;
	if (_lwp_unpark(lid, NULL) != 0)
		return 4;
	if (!wait_for(&thread_done, 5))
		return 5;
	/* 0, or EALREADY if the unpark came before the park. */
	if (thread_result != 0 &&
	    !(thread_result == -1 && thread_errno == EALREADY))
		return 6;
	return 0;
}

/* _lwp_unpark_all() unparks the threads in an array. */
static int unpark_array(void)
{
	lwpid_t lid;
	ssize_t max;

	if ((max = _lwp_unpark_all(NULL, 0, NULL)) < 1)
		return 1;
	if ((lid = start_thread(park_thread, NULL)) == 0)
		return 2;
	if (!wait_for(&thread_ready, 5))
		return 3;
	usleep(100000);
	if (_lwp_unpark_all(&lid, 1, NULL) != 0)
		return 4;
	if (!wait_for(&thread_done, 5))
		return 5;
	return 0;
}

static void on_usr1(int sig)
{
	handler_lid = _lwp_self();
	handler_calls++;
}

/* A signal interrupts a park with EINTR. */
static int signal_interrupts_park(void)
{
	signal(SIGUSR1, on_usr1);
	if (start_thread(park_thread, NULL) == 0)
		return 1;
	if (!wait_for(&thread_ready, 5))
		return 2;
	usleep(100000);
	if (_lwp_kill(thread_lid, SIGUSR1) != 0)
		return 3;
	if (!wait_for(&thread_done, 5))
		return 4;
	if (thread_result != -1 || thread_errno != EINTR)
		return 5;
	if (handler_calls != 1 || handler_lid != thread_lid)
		return 6;
	return 0;
}

/* _lwp_wakeup() interrupts a park, and fails for a thread that does not
 * park.
 */
static int wakeup(void)
{
	if (start_thread(park_thread, NULL) == 0)
		return 1;
	if (!wait_for(&thread_ready, 5))
		return 2;
	usleep(100000);
	if (_lwp_wakeup(thread_lid) != 0)
		return 3;
	if (!wait_for(&thread_done, 5))
		return 4;
	if (thread_result != -1 || thread_errno != EINTR)
		return 5;
	if (_lwp_wakeup(_lwp_self()) != -1 || errno != ENODEV)
		return 6;
	return 0;
}

static int read_fd;

static void read_thread(void *arg)
{
	char c;

	thread_lid = _lwp_self();
	thread_ready = 1;
	thread_result = read(read_fd, &c, 1);
	thread_errno = errno;
	thread_done = 1;
	_lwp_exit();
}

/* _lwp_wakeup() interrupts a call that waits in VFS, as pthread_cancel(3)
 * needs for its cancellation points: read(2) from an empty pipe gives EINTR.
 * The thread gets no signal and continues.
 */
static int wakeup_read(void)
{
	int fds[2];

	if (pipe(fds) != 0)
		return 1;
	read_fd = fds[0];
	if (start_thread(read_thread, NULL) == 0)
		return 2;
	if (!wait_for(&thread_ready, 5))
		return 3;
	usleep(200000);
	if (thread_done)
		return 4;
	if (_lwp_wakeup(thread_lid) != 0)
		return 5;
	if (!wait_for(&thread_done, 5))
		return 6;
	if (thread_result != -1 || thread_errno != EINTR)
		return 7;
	return 0;
}

/* _lwp_kill() and _lwp_unpark() accept only threads of the caller. */
static int other_process(void)
{
	lwpid_t self = _lwp_self();
	pid_t pid;
	int status, r = 0;

	/* The ID of a thread in the parent process. */
	if ((pid = fork()) == 0) {
		if (_lwp_kill(main_lid, 0) != -1 || errno != ESRCH)
			_exit(1);
		if (_lwp_unpark(main_lid, NULL) != -1 || errno != ESRCH)
			_exit(2);
		if (_lwp_self() == main_lid)
			_exit(3);
		_exit(0);
	}
	waitpid(pid, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		r = 10 + (WIFEXITED(status) ? WEXITSTATUS(status) : 0);
	if (_lwp_kill(self, 0) != 0)
		r = 4;
	return r;
}

/* A thread can name itself and another thread; the name is per thread. */
static int names(void)
{
	char name[32];

	if (start_thread(park_thread, NULL) == 0)
		return 1;
	if (!wait_for(&thread_ready, 5))
		return 2;
	if (_lwp_setname(0, "main-thread") != 0)
		return 3;
	if (_lwp_setname(thread_lid, "worker") != 0)
		return 4;
	if (_lwp_getname(0, name, sizeof(name)) != 0 ||
	    strcmp(name, "main-thread") != 0)
		return 5;
	if (_lwp_getname(thread_lid, name, sizeof(name)) != 0 ||
	    strcmp(name, "worker") != 0)
		return 6;
	_lwp_unpark(thread_lid, NULL);
	return 0;
}

static void park_long_thread(void *arg)
{
	thread_ready = 1;
	park_ms(1000);
	_lwp_exit();
}

static int exit_with_parked_thread(void)
{
	if (start_thread(park_long_thread, NULL) == 0)
		return 1;
	wait_for(&thread_ready, 5);
	usleep(50000);
	exit(0);	/* the parked thread ends with the process */
}

static void unpark_later_thread(void *arg)
{
	struct timespec ts = { 2, 500000000 };

	/* usleep(3) does not accept 1 second or more. */
	nanosleep(&ts, NULL);
	_lwp_unpark(main_lid, NULL);
	_lwp_exit();
}

/* Park with no time-out until a helper thread unparks this thread after
 * 2.5 seconds. Only a stale time-out in the slot can end the park before.
 */
static int park_without_timeout(void)
{
	double start = now();

	main_lid = _lwp_self();
	if (start_thread(unpark_later_thread, NULL) == 0)
		return 1;
	if (_lwp_park(CLOCK_MONOTONIC, 0, NULL, 0, NULL, NULL) != 0 &&
	    errno != EALREADY)
		return 2;
	if (now() - start < 2.4)
		return 3;
	return 0;
}

/*
 * The time-out of a park ends when its thread ends. A time-out that stays
 * after an exit would end the park of a later process in the same slot.
 */
static int timeout_ends_with_thread(void)
{
	double start;
	pid_t pids[8];
	int i, status, early = 0;

	if (in_child(exit_with_parked_thread) != 0)
		return 1;
	/* New processes get free slots, maybe the slot of the old thread. */
	start = now();
	for (i = 0; i < 8; i++) {
		if ((pids[i] = fork()) == 0)
			_exit(park_without_timeout());
	}
	for (i = 0; i < 8; i++) {
		waitpid(pids[i], &status, 0);
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
			early++;
	}
	if (early)
		return 2;
	return 0;
}

static int yield(void)
{
	return sched_yield() == 0 ? 0 : 1;
}

static void run(const char *title, int (*func)(void))
{
	int status = in_child(func);

	if (status != 0) {
		char text[200];

		snprintf(text, sizeof(text), "%s (status %d)", title, status);
		check(text, 0);
	} else {
		check(title, 1);
	}
}

int main(void)
{
	main_lid = _lwp_self();

	run("an unpark before the park is kept", unpark_first);
	run("a relative time-out ends the park in time", relative_timeout);
	run("an absolute time-out ends the park in time", absolute_timeout);
	run("an unpark from another thread ends the park", unpark_other);
	run("_lwp_unpark_all ends the parks", unpark_array);
	run("a signal to one thread interrupts its park", signal_interrupts_park);
	run("_lwp_wakeup interrupts a park", wakeup);
	run("_lwp_wakeup interrupts a read from a pipe", wakeup_read);
	run("threads of other processes are not visible", other_process);
	run("each thread has its own name", names);
	run("a park time-out ends with its thread", timeout_ends_with_thread);
	run("sched_yield returns 0", yield);

	return failures ? 1 : 0;
}
