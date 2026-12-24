/*
 * mutex_timedlock: pthread_mutex_timedlock() (POSIX).
 *
 * Root cause: libpthread did not have pthread_mutex_timedlock(), thus the
 * C11 threads of Mesa (mtx_timedlock()) did not compile. The checks: a
 * free mutex locks at once; a held mutex gives ETIMEDOUT after the time
 * limit and not much later; a bad time gives EINVAL; a waiter that times
 * out leaves the mutex in a good state, and a second waiter gets the mutex
 * when the owner unlocks it.
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static int failures;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

static struct timespec
after(long ms)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += ms / 1000;
	ts.tv_nsec += (ms % 1000) * 1000000L;
	if (ts.tv_nsec >= 1000000000L) {
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000L;
	}
	return ts;
}

static double
now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void *
timed_waiter(void *arg)
{
	struct timespec ts = after(300);
	double t0 = now(), dt;
	int r;

	(void)arg;
	r = pthread_mutex_timedlock(&m, &ts);
	dt = now() - t0;
	check(r == ETIMEDOUT, "a held mutex gives ETIMEDOUT");
	check(dt >= 0.25 && dt < 2.0, "ETIMEDOUT comes at the time limit");
	return NULL;
}

static void *
long_waiter(void *arg)
{
	struct timespec ts = after(5000);

	(void)arg;
	check(pthread_mutex_timedlock(&m, &ts) == 0,
	    "a waiter gets the mutex when the owner unlocks it");
	pthread_mutex_unlock(&m);
	return NULL;
}

int
main(void)
{
	struct timespec ts, bad;
	pthread_t a, b;

	alarm(30);
	ts = after(1000);
	check(pthread_mutex_timedlock(&m, &ts) == 0, "a free mutex locks");

	/* Held by main: one waiter times out, one waits until the unlock. */
	pthread_create(&b, NULL, long_waiter, NULL);
	pthread_create(&a, NULL, timed_waiter, NULL);
	pthread_join(a, NULL);
	bad = after(1000);
	bad.tv_nsec = 1000000000L;
	check(pthread_mutex_timedlock(&m, &bad) == EINVAL,
	    "a bad time gives EINVAL");
	usleep(100000);
	pthread_mutex_unlock(&m);
	pthread_join(b, NULL);

	ts = after(1000);
	check(pthread_mutex_timedlock(&m, &ts) == 0 &&
	    pthread_mutex_unlock(&m) == 0, "the mutex works after a timeout");

	if (failures == 0)
		printf("mutex_timedlock: all checks pass\n");
	return failures != 0;
}
