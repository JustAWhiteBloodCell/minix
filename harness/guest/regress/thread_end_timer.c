/*
 * The end of a thread that parks with a time-out removes its timer from
 * the timer list of PM.
 *
 * Root cause: PM sets a timer (mp_wait_timer) for a park with a time-out.
 * exit_proc() cancels it, but thread_end() did not. When a process ends
 * (or calls exec) while one of its threads parks with a time-out, the slot
 * of the thread became free with its timer in the timer list. A new
 * process or thread in that slot calls init_timer(), which sets the
 * function and the next pointer of the timer to NULL while the timer is in
 * the list. When the time-out came, PM called address 0 and stopped: the
 * kernel panics ("sig manager 2 gets lethal signal"). On a NUC with an
 * Intel GPU, the threads of i915 caused this at boot time.
 *
 * The child makes a thread that waits with a time-out of TIMEOUT seconds,
 * and exits. PM gives the slots in turn (get_free_slot()), thus the parent
 * then makes and joins more threads than there are slots: one of them gets
 * the slot of the thread of the child. Then the parent waits until the
 * time-out is over. If the timer stays in the list, PM stops and the node
 * panics: the check does not end.
 */
#include <sys/types.h>
#include <sys/wait.h>

#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define TIMEOUT		8	/* seconds */
#define REUSE		600	/* threads that the parent makes */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static volatile int waiting;

static void *
timed_waiter(void *arg)
{
	struct timespec ts;

	(void)arg;
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += TIMEOUT;
	pthread_mutex_lock(&lock);
	waiting = 1;
	pthread_cond_timedwait(&cond, &lock, &ts);
	pthread_mutex_unlock(&lock);
	return NULL;
}

static void *
nothing(void *arg)
{

	return arg;
}

int
main(void)
{
	struct timespec start, now;
	pthread_t tid;
	pid_t pid;
	int i, status, made = 0;

	alarm(60);
	clock_gettime(CLOCK_MONOTONIC, &start);
	if ((pid = fork()) < 0) {
		perror("fork");
		return 1;
	}
	if (pid == 0) {
		/* The process ends while its thread waits with a time-out. */
		if (pthread_create(&tid, NULL, timed_waiter, NULL) != 0)
			_exit(2);
		while (!waiting)
			usleep(10000);
		usleep(100000);
		_exit(0);
	}
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		printf("FAIL: the child did not make its thread (status 0x%x)\n",
		    status);
		return 1;
	}

	/* Use each slot of PM again. */
	for (i = 0; i < REUSE; i++) {
		if (pthread_create(&tid, NULL, nothing, NULL) != 0)
			continue;
		pthread_join(tid, NULL);
		made++;
	}
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (now.tv_sec - start.tv_sec >= TIMEOUT)
		printf("note: the threads took %ld s, more than the time-out\n",
		    (long)(now.tv_sec - start.tv_sec));

	/* Wait until the time-out of the thread of the child is over. */
	sleep(TIMEOUT + 2);

	if (made < REUSE / 2) {
		printf("FAIL: only %d of %d threads were made\n", made, REUSE);
		return 1;
	}
	printf("PASS  PM lives after the time-out of a thread that ended\n");
	return 0;
}
