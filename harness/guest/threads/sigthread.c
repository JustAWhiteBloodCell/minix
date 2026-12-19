/*
 * A signal for the process goes to a thread that does not block it
 * (POSIX). PM keeps the signal mask of each thread in its slot, and kill(2)
 * sends a signal to the leader slot of the process.
 *
 * 1. The main thread blocks SIGUSR1 and another thread does not: kill()
 *    runs the handler in the other thread.
 * 2. All threads block SIGUSR2: kill() makes the signal pending. When a
 *    thread unblocks it, the handler runs in that thread.
 *
 * The handler knows the worker by a thread-local flag that the worker sets
 * first: the worker can take a signal before pthread_create() returns in
 * the main thread and sets the thread ID.
 */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static int failures;
static pthread_t worker;
static __thread volatile sig_atomic_t is_worker;
static volatile sig_atomic_t usr1_in_worker, usr1_in_main;
static volatile sig_atomic_t usr2_in_worker, usr2_in_main;
static volatile int stop;

static void
check(int ok, const char *title)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static void
handler(int signo)
{
	int in_worker = is_worker;

	if (signo == SIGUSR1) {
		if (in_worker) usr1_in_worker = 1; else usr1_in_main = 1;
	} else {
		if (in_worker) usr2_in_worker = 1; else usr2_in_main = 1;
	}
}

static void *
spin(void *arg)
{
	sigset_t s, u;

	is_worker = 1;
	/* The thread gets the mask of the main thread: it blocks SIGUSR2,
	 * and does not block SIGUSR1.
	 */
	sigemptyset(&u);
	sigaddset(&u, SIGUSR1);
	pthread_sigmask(SIG_UNBLOCK, &u, NULL);
	sigemptyset(&s);
	sigaddset(&s, SIGUSR2);
	while (!stop) {
		if (usr1_in_worker && arg != NULL) {
			/* Step 2: unblock SIGUSR2 in this thread. */
			pthread_sigmask(SIG_UNBLOCK, &s, NULL);
			arg = NULL;
		}
	}
	return NULL;
}

int
main(void)
{
	sigset_t s;
	int i;

	signal(SIGUSR1, handler);
	signal(SIGUSR2, handler);
	sigemptyset(&s);
	sigaddset(&s, SIGUSR1);
	sigaddset(&s, SIGUSR2);
	pthread_sigmask(SIG_BLOCK, &s, NULL);

	pthread_create(&worker, NULL, spin, NULL);
	usleep(100000);

	kill(getpid(), SIGUSR2);	/* blocked in all threads: pending */
	kill(getpid(), SIGUSR1);
	for (i = 0; i < 200 && !usr1_in_worker; i++)
		usleep(10000);
	check(usr1_in_worker && !usr1_in_main, "a signal for the process "
	    "goes to a thread that does not block it");
	check(!usr2_in_worker && !usr2_in_main, "a signal that all threads "
	    "block stays pending");

	stop = 1;
	pthread_join(worker, NULL);
	stop = 0;

	/* Step 2: a new thread blocks SIGUSR2, then unblocks it. */
	pthread_create(&worker, NULL, spin, (void *)1);
	for (i = 0; i < 200 && !usr2_in_worker; i++)
		usleep(10000);
	check(usr2_in_worker && !usr2_in_main, "a pending signal of the "
	    "process goes to the thread that unblocks it");
	stop = 1;
	pthread_join(worker, NULL);
	return failures != 0;
}
