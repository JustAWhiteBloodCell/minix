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

/*
 * Retrieve the uptime and the real time in clock ticks since the boot as
 * 64-bit values, which do not wrap, and the boot time. Use them for
 * absolute times: the clock_t values of getuptime() wrap.
 */
int
getuptime64(uint64_t * uptime, uint64_t * realtime, time_t * boottime)
{
	struct minix_kerninfo *minix_kerninfo;
	volatile struct kclockinfo *kci;
	uint64_t kernel_up, kernel_real;
	int64_t delta;
	uint32_t seq;
	clock_t now;

	minix_kerninfo = get_minix_kerninfo();
	kci = minix_kerninfo->kclockinfo;
	now = getticks();

	/*
	 * See struct kclockinfo for the sequence number. The uptime and the
	 * real time must be of the same tick.
	 */
	do {
		seq = kci->seq;
		__insn_barrier();
		kernel_up = ((uint64_t) kci->uptime_hi << 32) | kci->uptime;
		kernel_real = ((uint64_t) kci->realtime_hi << 32) |
		    kci->realtime;
		__insn_barrier();
	} while ((seq & 1) || kci->seq != seq ||
	    (clock_t) kernel_up != kci->uptime);

	/*
	 * The current tick of the time page can be some ticks before or
	 * after the tick of the kernel: add the signed difference.
	 */
	delta = (int32_t) (now - (clock_t) kernel_up);
	if (uptime != NULL)
		*uptime = kernel_up + delta;
	if (realtime != NULL)
		*realtime = kernel_real + delta;
	if (boottime != NULL)
		*boottime = kci->boottime;

	return OK;
}
