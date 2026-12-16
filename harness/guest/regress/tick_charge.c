/*
 * Check that the clock ticks charge a process that runs for less than one
 * tick at a time.
 *
 * The kernel charges a clock tick to the process that runs on the CPU when
 * the tick comes. This process runs for some milliseconds, which is less
 * than one tick, then makes a system call and waits for the reply. Then the
 * CPU can become idle. If the kernel starts a full tick again each time that the CPU stops being idle,
 * no tick comes while the process runs. The process then gets no user time,
 * its ITIMER_VIRTUAL and ITIMER_PROF timers do not run, and the kernel does
 * not preempt it.
 *
 * Usage: tick_charge SECONDS
 */
#include <sys/times.h>
#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define BURST	1000000		/* loop iterations between two system calls */

int
main(int argc, char **argv)
{
	struct tms t0, t1;
	clock_t r0, r1, charged;
	unsigned long bursts = 0;
	volatile unsigned long n = 0;
	time_t end;

	if (argc != 2)
		errx(1, "usage: tick_charge SECONDS");

	if ((r0 = times(&t0)) == (clock_t)-1)
		err(1, "times");
	end = time(NULL) + atoi(argv[1]);
	while (time(NULL) < end) {
		int i;

		for (i = 0; i < BURST; i++)
			n++;
		bursts++;
	}
	if ((r1 = times(&t1)) == (clock_t)-1)
		err(1, "times");

	/* A burst must be shorter than one tick, else the check is not valid. */
	if (bursts < (unsigned long)(r1 - r0)) {
		printf("FAIL %lu bursts in %ld ticks: make BURST smaller\n",
		    bursts, (long)(r1 - r0));
		return 1;
	}

	/* The process uses the CPU all the time: user time and system time
	 * together must be most of the real time.
	 */
	charged = (t1.tms_utime - t0.tms_utime) + (t1.tms_stime - t0.tms_stime);
	printf("%s real %ld ticks, %lu bursts, user %ld, system %ld\n",
	    charged * 2 >= r1 - r0 ? "ok" : "FAIL", (long)(r1 - r0), bursts,
	    (long)(t1.tms_utime - t0.tms_utime),
	    (long)(t1.tms_stime - t0.tms_stime));
	return charged * 2 >= r1 - r0 ? 0 : 1;
}
