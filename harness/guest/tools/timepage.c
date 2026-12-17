/*
 * Check the time page of the kernel (struct minix_timepage).
 *
 * Usage: timepage WORKERS READS
 *
 * libc reads CLOCK_MONOTONIC, CLOCK_REALTIME and gettimeofday(2) from the
 * time page, without a call to PM. The tool checks that:
 *
 * 1. The kernel gives the time page with a valid monotonic and real time.
 * 2. The time from the page agrees with the time from PM. PM gives the
 *    time in clock ticks: the time from the page must not be before the
 *    time that PM gave before it, and not more than two ticks after the
 *    time that PM gives after it.
 * 3. The monotonic time does not go back, also between processes on
 *    different CPUs. WORKERS processes read the time READS times each. A
 *    shared value keeps the largest time that a process read. Each process
 *    reads the shared value, then the time: the time must not be smaller.
 * 4. A call costs much less than a call to PM.
 *
 * Output: "timepage FLAGS DISAGREE BACK PAGE_CYCLES PM_CYCLES", the flags
 * of the page (0 if there is no page), the reads that do not agree with PM,
 * the reads that went back, and the TSC cycles of one clock_gettime(2) and
 * of one call to PM. Exit status 1 if a check fails.
 */
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/wait.h>

#include <lib.h>
#include <minix/type.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define AGREE_READS	2000
#define COST_PAGE	200000
#define COST_PM		20000
#define SLACK_NS	1000		/* rounding of the page and of PM */

static uint64_t
rdtsc(void)
{
	uint32_t lo, hi;

	__asm __volatile("rdtsc" : "=a" (lo), "=d" (hi));
	return ((uint64_t) hi << 32) | lo;
}

static int64_t
ns(const struct timespec *ts)
{
	return (int64_t) ts->tv_sec * 1000000000LL + ts->tv_nsec;
}

/* Get the time of 'clock' from PM, as libc did without the time page. */
static int64_t
pm_time(int clock)
{
	message m;
	struct timespec ts;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_time.clk_id = clock;
	if (_syscall(PM_PROC_NR, PM_CLOCK_GETTIME, &m) < 0) {
		perror("PM_CLOCK_GETTIME");
		exit(1);
	}
	ts.tv_sec = m.m_pm_lc_time.sec;
	ts.tv_nsec = m.m_pm_lc_time.nsec;
	return ns(&ts);
}

static int64_t
page_time(int clock)
{
	struct timespec ts;

	if (clock_gettime(clock, &ts) != 0) {
		perror("clock_gettime");
		exit(1);
	}
	return ns(&ts);
}

/* Return the reads of the page that do not agree with PM. */
static long
disagree(int clock, int64_t tick)
{
	int64_t before, now, after;
	long bad = 0, i;

	for (i = 0; i < AGREE_READS; i++) {
		before = pm_time(clock);
		now = page_time(clock);
		after = pm_time(clock);
		if (now < before - SLACK_NS || now > after + 2 * tick + SLACK_NS) {
			if (bad++ < 5)
				printf("%s: PM %lld, page %lld, PM %lld\n",
				    clock == CLOCK_MONOTONIC ? "monotonic" :
				    "real", (long long) before, (long long) now,
				    (long long) after);
		}
	}
	return bad;
}

/* The time that the workers share, with a lock (i386 has no 64-bit atomic
 * operations in the default target).
 */
struct shared {
	volatile int lock;
	volatile int64_t last;		/* the largest time that a worker read */
	volatile long back;		/* the reads that went back */
};

static void
lock(struct shared *sh)
{
	while (__sync_lock_test_and_set(&sh->lock, 1))
		continue;
}

static void
unlock(struct shared *sh)
{
	__sync_lock_release(&sh->lock);
}

/* Return the reads of all workers that went back. */
static long
back(long workers, long reads)
{
	struct shared *sh;
	long bad = 0, i, j;
	int status;

	sh = mmap(NULL, sizeof(*sh), PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_SHARED, -1, 0);
	if (sh == MAP_FAILED) {
		perror("mmap");
		exit(1);
	}
	sh->lock = 0;
	sh->last = 0;
	sh->back = 0;

	for (i = 0; i < workers; i++) {
		if (fork() != 0)
			continue;
		for (j = 0; j < reads; j++) {
			int64_t last, now;

			lock(sh);
			last = sh->last;
			unlock(sh);
			now = page_time(CLOCK_MONOTONIC);
			lock(sh);
			if (now < last)
				sh->back++;
			if (now > sh->last)
				sh->last = now;
			unlock(sh);
		}
		_exit(0);
	}
	for (i = 0; i < workers; i++)
		if (wait(&status) == -1 || !WIFEXITED(status) ||
		    WEXITSTATUS(status) != 0)
			bad++;
	return bad + sh->back;
}

int
main(int argc, char **argv)
{
	struct minix_kerninfo *ki;
	uint32_t flags = 0;
	uint64_t start, page_cycles, pm_cycles;
	int64_t tick;
	long workers, reads, bad_agree, bad_back, i;

	if (argc != 3) {
		fprintf(stderr, "usage: timepage WORKERS READS\n");
		return 2;
	}
	workers = atol(argv[1]);
	reads = atol(argv[2]);

	/* Without the time page in the headers, the tool measures PM only. */
#ifdef MINIX_KIF_TIMEPAGE
	ki = get_minix_kerninfo();
	if (ki->ki_flags & MINIX_KIF_TIMEPAGE)
		flags = ki->timepage->tp_flags;
#else
	(void) ki;
#endif

	tick = 1000000000LL / sysconf(_SC_CLK_TCK);
	bad_agree = disagree(CLOCK_MONOTONIC, tick) +
	    disagree(CLOCK_REALTIME, tick);
	bad_back = back(workers, reads);

	start = rdtsc();
	for (i = 0; i < COST_PAGE; i++)
		(void) page_time(CLOCK_MONOTONIC);
	page_cycles = (rdtsc() - start) / COST_PAGE;
	start = rdtsc();
	for (i = 0; i < COST_PM; i++)
		(void) pm_time(CLOCK_MONOTONIC);
	pm_cycles = (rdtsc() - start) / COST_PM;

	printf("timepage %u %ld %ld %llu %llu\n", flags, bad_agree, bad_back,
	    (unsigned long long) page_cycles, (unsigned long long) pm_cycles);
	return flags != 0x3 /* MINIX_TP_MONOTONIC | MINIX_TP_REALTIME */ ||
	    bad_agree != 0 || bad_back != 0 || page_cycles * 10 > pm_cycles;
}
