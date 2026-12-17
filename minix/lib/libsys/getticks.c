#include "sysutil.h"

/*
 * Return the number of clock ticks since system boot.  Note that the value may
 * wrap on overflow.
 *
 * The tick comes from the time page of the kernel if it is valid. The kernel
 * counts its ticks from the same TSC value, but some time after the TSC
 * passes them, and later when the boot CPU is idle. A timer that starts from
 * a tick that is behind ends too early: thus the services use the current
 * tick of the page.
 */
clock_t
getticks(void)
{
	struct minix_kerninfo *ki;
	uint64_t ns;

	ki = get_minix_kerninfo();
	if (minix_timepage_uptime(&ns) == 0)
		return (clock_t) (ns / 1000 * ki->kclockinfo->hz / 1000000);

	/* We assume atomic 32-bit field retrieval.  TODO: 64-bit support. */
	return ki->kclockinfo->uptime;
}
