/*
 * One program can have 500 threads that all wait at the same time.
 *
 * Each thread has a slot in the process tables of the kernel, PM, VFS and VM.
 * With tables of 256 slots, pthread_create(3) fails with EAGAIN before
 * thread 200. ZFS makes some hundreds of threads (docs/zfs.md).
 *
 * The threads wait on a condition variable. When all threads wait, the
 * program wakes them all, and each must run and end.
 *
 * Usage: thread_many [threads]
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define THREADS		500
#define TIME_LIMIT	60	/* seconds */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t start = PTHREAD_COND_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static int waiting, started, woke;

static void *
wait_for_start(void *arg)
{
	pthread_mutex_lock(&lock);
	waiting++;
	pthread_cond_signal(&ready);
	while (!started)
		pthread_cond_wait(&start, &lock);
	woke++;
	pthread_mutex_unlock(&lock);
	return arg;
}

static double
now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

int
main(int argc, char **argv)
{
	pthread_t *threads;
	double begin, made, ended;
	int i, n, r;

	n = argc > 1 ? atoi(argv[1]) : THREADS;
	alarm(TIME_LIMIT);
	if ((threads = calloc(n, sizeof(*threads))) == NULL) {
		printf("FAIL: calloc\n");
		return 1;
	}

	begin = now_ms();
	for (i = 0; i < n; i++) {
		r = pthread_create(&threads[i], NULL, wait_for_start, NULL);
		if (r != 0) {
			printf("FAIL: thread %d: %s\n", i, strerror(r));
			return 1;
		}
	}
	pthread_mutex_lock(&lock);
	while (waiting < n)
		pthread_cond_wait(&ready, &lock);
	made = now_ms();
	started = 1;
	pthread_cond_broadcast(&start);
	pthread_mutex_unlock(&lock);
	for (i = 0; i < n; i++)
		pthread_join(threads[i], NULL);
	ended = now_ms();

	printf("%s: %d of %d threads woke; made in %.1f ms, ended in %.1f ms\n",
	    woke == n ? "ok" : "FAIL", woke, n, made - begin, ended - made);
	return woke != n;
}
