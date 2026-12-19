/*
 * Print the TSC of this CPU and the TSC frequency that the kernel uses.
 *
 * Usage: tscfreq
 * Output: "tscfreq TSC HZ". HZ comes from the multiplier of the time page
 * (nanoseconds per TSC cycle, times 2^32), and is 0 if the time page is not
 * valid. The harness runs the tool twice, and compares HZ with the TSC
 * cycles between the runs divided by the host time between them.
 */
#include <lib.h>
#include <minix/type.h>

#include <stdint.h>
#include <stdio.h>

static uint64_t
rdtsc(void)
{
	uint32_t lo, hi;

	__asm __volatile("rdtsc" : "=a" (lo), "=d" (hi));
	return ((uint64_t)hi << 32) | lo;
}

int
main(void)
{
	struct minix_kerninfo *ki = get_minix_kerninfo();
	uint64_t hz = 0;

	if (ki != NULL && (ki->ki_flags & MINIX_KIF_TIMEPAGE) &&
	    ki->timepage->tp_mult != 0)
		hz = (1000000000ULL << 32) / ki->timepage->tp_mult;
	printf("tscfreq %llu %llu\n", (unsigned long long)rdtsc(),
	    (unsigned long long)hz);
	return 0;
}
