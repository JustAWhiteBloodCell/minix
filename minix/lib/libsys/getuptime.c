#include "sysutil.h"

/*
 * Retrieve the system's uptime (number of clock ticks since system boot),
 * real time (corrected number of clock ticks since system boot), and
 * boot time (in number of seconds since the UNIX epoch).
 *
 * The uptime is the current tick (see getticks()). The real time keeps its
 * difference from the uptime in the kernel.
 */
int
getuptime(clock_t * uptime, clock_t * realtime, time_t * boottime)
{
	struct minix_kerninfo *minix_kerninfo;
	volatile struct kclockinfo *kci;
	clock_t now, kernel_up, kernel_real;

	minix_kerninfo = get_minix_kerninfo();
	kci = minix_kerninfo->kclockinfo;
	now = getticks();

	/* We assume atomic 32-bit field retrieval.  TODO: 64-bit support. */
	if (uptime != NULL)
		*uptime = now;
	if (realtime != NULL) {
		/* The boot CPU can count a tick between the two reads. */
		do {
			kernel_up = kci->uptime;
			kernel_real = kci->realtime;
		} while (kci->uptime != kernel_up);
		*realtime = kernel_real + (now - kernel_up);
	}
	if (boottime != NULL)
		*boottime = minix_kerninfo->kclockinfo->boottime;

	return OK;
}
