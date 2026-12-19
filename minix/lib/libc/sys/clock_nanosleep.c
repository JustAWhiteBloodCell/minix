/*
 * clock_nanosleep() - Sleep until a time on a clock, or for an interval.
 *
 * The sleep itself is nanosleep(). nanosleep() waits for an interval of
 * the system uptime, thus it does not change when the time of day is set.
 * An absolute time is changed into an interval on the given clock. If the
 * clock is CLOCK_REALTIME and the time of day is set during the sleep, the
 * loop calculates the interval again until the clock is at the given time.
 *
 * As POSIX tells, the function returns an error number and does not set
 * errno.
 */

#include <sys/cdefs.h>
#include "namespace.h"

#include <errno.h>
#include <time.h>

#define NSEC_PER_SEC	1000000000L

int
clock_nanosleep(clockid_t clock_id, int flags, const struct timespec *rqtp,
	struct timespec *rmtp)
{
	struct timespec now, interval;
	int saved_errno, r;

	switch (clock_id) {
	case CLOCK_REALTIME:
	case CLOCK_MONOTONIC:
		break;
	default:
		return EINVAL;
	}

	if (rqtp == NULL)
		return EFAULT;
	if (rqtp->tv_nsec < 0 || rqtp->tv_nsec >= NSEC_PER_SEC)
		return EINVAL;

	saved_errno = errno;
	r = 0;

	if (!(flags & TIMER_ABSTIME)) {
		if (nanosleep(rqtp, rmtp) == -1)
			r = errno;
		errno = saved_errno;
		return r;
	}

	for (;;) {
		if (clock_gettime(clock_id, &now) == -1) {
			r = errno;
			break;
		}
		if (timespeccmp(&now, rqtp, >=))
			break;
		timespecsub(rqtp, &now, &interval);
		if (nanosleep(&interval, NULL) == -1) {
			r = errno;
			break;
		}
	}

	errno = saved_errno;
	return r;
}
