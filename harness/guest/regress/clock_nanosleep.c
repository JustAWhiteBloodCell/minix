/*
 * clock_nanosleep(2) sleeps for an interval or until an absolute time on
 * CLOCK_MONOTONIC and CLOCK_REALTIME, and gives an error number.
 *
 * Root cause of the issue: libc had no clock_nanosleep(), although
 * <time.h> declares it. A program that uses it (supervise-daemon and
 * openrc-init of OpenRC) did not link.
 *
 * The check sleeps for an interval and until an absolute time on each
 * clock, and measures the sleep on CLOCK_MONOTONIC. It also examines that
 * an incorrect clock or interval gives the error number as the return
 * value, and that errno does not change.
 */
#include <errno.h>
#include <stdio.h>
#include <time.h>

#define NSEC_PER_MSEC	1000000L

static int fail;

static long
msec_since(const struct timespec *start)
{
	struct timespec now, d;

	clock_gettime(CLOCK_MONOTONIC, &now);
	timespecsub(&now, start, &d);
	return d.tv_sec * 1000 + d.tv_nsec / NSEC_PER_MSEC;
}

static void
check_sleep(const char *name, clockid_t clock_id, int flags)
{
	struct timespec start, t, now;
	long ms;
	int r;

	t.tv_sec = 0;
	t.tv_nsec = 300 * NSEC_PER_MSEC;
	if (flags & TIMER_ABSTIME) {
		clock_gettime(clock_id, &now);
		timespecadd(&now, &t, &t);
	}

	clock_gettime(CLOCK_MONOTONIC, &start);
	r = clock_nanosleep(clock_id, flags, &t, NULL);
	ms = msec_since(&start);
	if (r != 0) {
		printf("FAIL: %s: clock_nanosleep gave %d\n", name, r);
		fail = 1;
	} else if (ms < 280 || ms > 2000) {
		printf("FAIL: %s: slept %ld ms, not 300 ms\n", name, ms);
		fail = 1;
	} else
		printf("ok: %s: slept %ld ms\n", name, ms);
}

static void
check_error(const char *name, clockid_t clock_id, long nsec, int expect)
{
	struct timespec t = { 0, nsec };
	int r;

	errno = 0;
	r = clock_nanosleep(clock_id, 0, &t, NULL);
	if (r != expect || errno != 0) {
		printf("FAIL: %s: gave %d (errno %d), not %d (errno 0)\n",
		    name, r, errno, expect);
		fail = 1;
	} else
		printf("ok: %s: gave %d\n", name, r);
}

static void
check_past(void)
{
	struct timespec start, t = { 1, 0 };
	long ms;
	int r;

	clock_gettime(CLOCK_MONOTONIC, &start);
	r = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL);
	ms = msec_since(&start);
	if (r != 0 || ms > 100) {
		printf("FAIL: time in the past: gave %d after %ld ms\n", r, ms);
		fail = 1;
	} else
		printf("ok: time in the past: no sleep\n");
}

int
main(void)
{
	check_sleep("monotonic interval", CLOCK_MONOTONIC, 0);
	check_sleep("monotonic absolute", CLOCK_MONOTONIC, TIMER_ABSTIME);
	check_sleep("realtime interval", CLOCK_REALTIME, 0);
	check_sleep("realtime absolute", CLOCK_REALTIME, TIMER_ABSTIME);
	check_past();
	check_error("clock 12345", 12345, 0, EINVAL);
	check_error("tv_nsec 1000000000", CLOCK_MONOTONIC, 1000000000L,
	    EINVAL);
	return fail;
}
