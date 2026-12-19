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
 * A burst must be shorter than one tick. The speed of the loop changes with
 * the CPU and with the load of the host of a virtual machine, thus the
 * program measures the loop first, and uses a burst of a tenth of a tick.
 *
 * Usage: tick_charge SECONDS
 */
#include <sys/times.h>
#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define PROBE	100000		/* loop iterations of a measurement */
#define PROBES	20		/* measurements; the fastest one counts */

static volatile unsigned long n;

static void
spin(unsigned long count)
{
	unsigned long i;

	for (i = 0; i < count; i++)
		n++;
}

static long
nsec_since(const struct timespec *t0)
{
	struct timespec t1;

	if (clock_gettime(CLOCK_MONOTONIC, &t1) != 0)
		err(1, "clock_gettime");
	return (t1.tv_sec - t0->tv_sec) * 1000000000L +
	    (t1.tv_nsec - t0->tv_nsec);
}

/* The loop iterations that take a tenth of a tick when nothing else runs. */
static unsigned long
burst_size(void)
{
	struct timespec t0;
	long ns, best = 0, tick_ns;
	int i;

	tick_ns = 1000000000L / sysconf(_SC_CLK_TCK);
	for (i = 0; i < PROBES; i++) {
		if (clock_gettime(CLOCK_MONOTONIC, &t0) != 0)
			err(1, "clock_gettime");
		spin(PROBE);
		ns = nsec_since(&t0);
		if (ns > 0 && (best == 0 || ns < best))
			best = ns;
	}
	if (best == 0)
		errx(1, "cannot measure the loop");
	return (unsigned long)((long long)PROBE * tick_ns / 10 / best) + 1;
}

int
main(int argc, char **argv)
{
	struct tms t0, t1;
	clock_t r0, r1, charged;
	unsigned long bursts = 0, burst;
	time_t end;

	if (argc != 2)
		errx(1, "usage: tick_charge SECONDS");

	burst = burst_size();
	if ((r0 = times(&t0)) == (clock_t)-1)
		err(1, "times");
	end = time(NULL) + atoi(argv[1]);
	while (time(NULL) < end) {
		spin(burst);
		/* time() reads the time page; getppid() is a call to PM. */
		(void)getppid();
		bursts++;
	}
	if ((r1 = times(&t1)) == (clock_t)-1)
		err(1, "times");

	/* A burst must be shorter than one tick, else the check is not valid. */
	if (bursts < (unsigned long)(r1 - r0)) {
		printf("FAIL %lu bursts of %lu iterations in %ld ticks: "
		    "a burst is longer than a tick\n",
		    bursts, burst, (long)(r1 - r0));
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
