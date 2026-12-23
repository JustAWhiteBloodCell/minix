/*
 * Several CPUs end the park of the same thread: 'park_race SECONDS'.
 *
 * Each thread parks, and in the same call unparks a random other thread. If
 * that thread parks, the kernel moves it to the CPU of the caller. Several
 * threads run at the same time, thus two of them often unpark the same thread,
 * and the parks have a time-out of one clock tick.
 *
 * Half of the time, a thread uses the FPU before it parks. Its CPU then runs a
 * thread that does not use the FPU, and still has the FPU state of the first
 * thread. If the kernel asks that CPU for the state, it releases the big kernel
 * lock during the wait. Then a different CPU can end the park. The kernel
 * panics (assert "RTS_ISSET(rp, RTS_PARKED)" in park_end()), or changes the CPU
 * of a thread that is on a run queue. The panic can stay without a message:
 * then the node only stops.
 */
#include <err.h>
#include <errno.h>
#include <lwp.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define THREADS	12

static volatile lwpid_t lwps[THREADS];
static long parks[THREADS];		/* the parks that did not end at once */
static time_t end;

static double
compute(double x)
{
	int i;

	for (i = 0; i < 20; i++)
		x = x * 1.0000001 + 0.5;
	return x;
}

static void *
run(void *arg)
{
	int me = (int)(long)arg, i;
	unsigned int seed = me + 1, random;
	struct timespec ts = { 0, 1000000 };
	volatile int delay;
	double x = me, want = me;

	lwps[me] = _lwp_self();
	for (i = 0; i < THREADS; i++)
		while (lwps[i] == 0)
			sched_yield();
	for (i = 0; i % 1000 != 0 || time(NULL) < end; i++) {
		random = rand_r(&seed) >> 4;
		if (random & 1) {
			x = compute(x);
			want = compute(want);
		}
		for (delay = (random >> 1) % 1024; delay > 0; delay--)
			continue;
		if (_lwp_park(CLOCK_MONOTONIC, 0, &ts,
		    lwps[(me + 1 + (random >> 11) % (THREADS - 1)) % THREADS],
		    NULL, NULL) == 0 || errno != EALREADY)
			parks[me]++;
	}
	return x == want ? NULL : arg + 1;
}

int
main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 5, failures = 0;
	pthread_t thread[THREADS];
	long i, total = 0;
	void *result;

	end = time(NULL) + seconds;
	alarm(seconds + 30);
	for (i = 0; i < THREADS; i++)
		if (pthread_create(&thread[i], NULL, run, (void *)i))
			errx(1, "pthread_create");
	for (i = 0; i < THREADS; i++) {
		pthread_join(thread[i], &result);
		total += parks[i];
		if (result != NULL) {
			printf("FAIL: thread %ld lost its FPU state\n", i);
			failures++;
		}
	}
	printf("%ld parks\n", total);
	if (total == 0) {
		printf("FAIL: no thread parked\n");
		failures++;
	}
	return failures != 0;
}
