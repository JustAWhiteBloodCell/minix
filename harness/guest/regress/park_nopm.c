/*
 * Check that a park and an unpark of a thread do not use PM.
 *
 * libpthread parks a thread for each wait on a mutex or a condition
 * variable, and unparks it for each wake-up. If _lwp_park() and
 * _lwp_unpark() are PM calls, each wait and each wake-up is an IPC round
 * trip to PM. A driver with threads (i915) then sends approximately 12
 * calls to PM for each request; under load PM uses all of the boot CPU, and
 * VFS and the processes below the priority of PM stop.
 *
 * Two threads hand a token to each other through a condition variable
 * ROUNDS times: each hand-off parks one thread and unparks the other. The
 * check reads the CPU time of PM from procfs before and after. If the
 * parks go to PM, PM uses a large part of the time of the hand-offs. The
 * program writes a FAIL line if PM used more than PM_TICKS_MAX ticks, and
 * also checks that the hand-offs are complete and that a timed wait times
 * out.
 */
#include <sys/time.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define ROUNDS		100000
#define PM_TICKS_MAX	20

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int turn;		/* 0: the main thread, 1: the other thread */
static int failures;

/* Return the user time of PM in clock ticks (field 8 of psinfo), or -1. */
static long
pm_ticks(void)
{
	DIR *d;
	struct dirent *e;
	char path[64], name[32], type[4];
	long ticks = -1, utime;
	FILE *f;
	int n;

	if ((d = opendir("/proc")) == NULL)
		return -1;
	while ((e = readdir(d)) != NULL && ticks < 0) {
		snprintf(path, sizeof(path), "/proc/%s/psinfo", e->d_name);
		if ((f = fopen(path, "r")) == NULL)
			continue;
		n = fscanf(f, "%*d %3s %*d %31s %*s %*d %*d %ld", type, name,
		    &utime);
		fclose(f);
		if (n == 3 && strcmp(type, "S") == 0 && strcmp(name, "pm") == 0)
			ticks = utime;
	}
	closedir(d);
	return ticks;
}

static void *
other(void *arg)
{
	int i;

	(void)arg;
	pthread_mutex_lock(&lock);
	for (i = 0; i < ROUNDS; i++) {
		while (turn != 1)
			pthread_cond_wait(&cv, &lock);
		turn = 0;
		pthread_cond_signal(&cv);
	}
	pthread_mutex_unlock(&lock);
	return NULL;
}

int
main(void)
{
	struct timespec t0, t1, deadline;
	pthread_t t;
	long before, after;
	double secs;
	int i, r;

	alarm(120);
	if ((before = pm_ticks()) < 0) {
		printf("FAIL: no psinfo of PM in /proc\n");
		return 1;
	}

	clock_gettime(CLOCK_MONOTONIC, &t0);
	pthread_create(&t, NULL, other, NULL);
	pthread_mutex_lock(&lock);
	for (i = 0; i < ROUNDS; i++) {
		turn = 1;
		pthread_cond_signal(&cv);
		while (turn != 0)
			pthread_cond_wait(&cv, &lock);
	}
	pthread_mutex_unlock(&lock);
	pthread_join(t, NULL);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	after = pm_ticks();

	secs = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
	printf("%d hand-offs in %.3f s; PM used %ld ticks\n", ROUNDS, secs,
	    after - before);
	if (after - before > PM_TICKS_MAX) {
		printf("FAIL: PM used %ld ticks for %d hand-offs (at most %d): "
		    "the parks go to PM\n", after - before, ROUNDS,
		    PM_TICKS_MAX);
		failures++;
	}

	/* A timed wait with no wake-up must end with ETIMEDOUT. */
	clock_gettime(CLOCK_REALTIME, &deadline);
	deadline.tv_nsec += 50000000;
	if (deadline.tv_nsec >= 1000000000) {
		deadline.tv_sec++;
		deadline.tv_nsec -= 1000000000;
	}
	pthread_mutex_lock(&lock);
	r = pthread_cond_timedwait(&cv, &lock, &deadline);
	pthread_mutex_unlock(&lock);
	if (r != ETIMEDOUT) {
		printf("FAIL: pthread_cond_timedwait gave %d, not ETIMEDOUT\n",
		    r);
		failures++;
	}

	return failures != 0;
}
