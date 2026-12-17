/*
 * The libsys timer of the NetBSD kernel programming interface. This file
 * does not include nbkpi.h: <minix/timers.h> needs the user headers
 * without _KERNEL.
 */
#include <minix/drivers.h>
#include <minix/timers.h>

#include "nbkpi_timer.h"

static minix_timer_t sys_timer;
static int initialized;

static void
sys_timer_expire(int arg)
{
	(void)arg;
	nbkpi_timers_expire();
}

void
nbkpi_alarm(clock_t time)
{
	clock_t now = getticks();

	if (!initialized) {
		init_timer(&sys_timer);
		initialized = 1;
	}
	set_timer(&sys_timer, tmr_is_first(time, now) ? 0 : time - now,
	    sys_timer_expire, 0);
}

void
nbkpi_alarm_cancel(void)
{
	if (initialized)
		cancel_timer(&sys_timer);
}

void
nbkpi_clock(clock_t now)
{
	expire_timers(now);
}

int
nbkpi_time_before_eq(clock_t a, clock_t b)
{
	return tmr_is_first(a, b);
}
