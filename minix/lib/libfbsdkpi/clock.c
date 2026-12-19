/*
 * The clock of libfbsdkpi: ticks(9) and jiffies.
 *
 * FreeBSD code and LinuxKPI read the tick counter (ticks, ticksl and the
 * Linux jiffies: one variable, subr_ticks.S) directly, also in loops that
 * wait for a time. A clock thread of the host part sets the counter from
 * the uptime of the process at each tick of the system clock, thus the
 * counter is correct to one tick of the system clock.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/time.h>

#include "fbsdkpi_host.h"
#include "shim.h"

static void
clock_update(void)
{

	atomic_store_rel_long((volatile u_long *)&ticksl,
	    (u_long)(fbsdkpi_host_uptime_ns() / (1000000000LL / hz)));
}

static void __dead2
clock_thread(void *arg __unused)
{

	for (;;) {
		clock_update();
		fbsdkpi_host_sleep_ns(1000000000LL / hz);
	}
}

void
fbsdkpi_clock_start(void)
{
	int error;

	clock_update();
	if ((error = fbsdkpi_host_thread_create(clock_thread, NULL)) != 0)
		panic("fbsdkpi_clock_start: no clock thread (error %d)",
		    error);
}

/* ppsratecheck(9): at most maxeps events in each second. */
int
eventratecheck(struct timeval *lasttime, int *cureps, int maxeps)
{
	int now;

	now = ticks;
	if (lasttime->tv_sec == 0 || (u_int)(now - lasttime->tv_sec) >= (u_int)hz) {
		lasttime->tv_sec = now;
		*cureps = 1;
		return (maxeps != 0);
	}
	(*cureps)++;
	return (maxeps < 0 || *cureps <= maxeps);
}
