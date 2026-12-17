/*
 * Check that a relative time-out does not end before its time.
 *
 * Usage: sleeptime REPEATS
 *
 * The kernel counts time-outs in clock ticks, and a time-out ends at a
 * tick. A call comes at some time in the current tick. Thus a time-out of
 * N ticks from the current tick can end up to one tick early. The servers
 * must add one tick to a relative time-out (as tvtohz() of FreeBSD does).
 * The tool measures nanosleep(2) (VFS select), the first expiry of an
 * ITIMER_REAL timer (PM) and _lwp_park(2) with a relative time-out (PM)
 * REPEATS times each, with CLOCK_MONOTONIC. A wait ends at a tick, so the
 * tool first runs for a different part of a tick before each wait.
 *
 * Output: "sleeptime EARLY_NANOSLEEP EARLY_ITIMER EARLY_PARK WORST_US", the
 * waits that ended early, and the largest early time in microseconds.
 * Exit status 1 if a wait ended early.
 */
#include <sys/time.h>
#include <lwp.h>

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define WAIT_NS	105000000LL	/* 6.3 ticks at 60 Hz: not a whole tick */

static volatile sig_atomic_t alarms;
static int64_t worst;

static int64_t
now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t) ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void
on_alarm(int sig)
{
	(void) sig;
	alarms++;
}

/* Run for the part 'i' / 'parts' of a clock tick. Return the time. */
static int64_t
offset(long i, long parts, int64_t tick)
{
	int64_t start = now();

	while (now() - start < tick * i / parts)
		continue;
	return now();
}

/* Return 1 if the wait from 'start' ended early. */
static int
early(int64_t start)
{
	int64_t short_ns = WAIT_NS - (now() - start);

	if (short_ns <= 0)
		return 0;
	if (short_ns > worst)
		worst = short_ns;
	return 1;
}

int
main(int argc, char **argv)
{
	struct timespec ts = { 0, WAIT_NS };
	struct itimerval it = { { 0, 0 }, { 0, WAIT_NS / 1000 } };
	sigset_t mask, old;
	long repeats, i, bad_sleep = 0, bad_itimer = 0, bad_park = 0;
	int64_t start, tick;

	if (argc != 2) {
		fprintf(stderr, "usage: sleeptime REPEATS\n");
		return 2;
	}
	repeats = atol(argv[1]);
	tick = 1000000000LL / sysconf(_SC_CLK_TCK);
	signal(SIGALRM, on_alarm);
	sigemptyset(&mask);
	sigaddset(&mask, SIGALRM);

	for (i = 0; i < repeats; i++) {
		start = offset(i, repeats, tick);
		if (nanosleep(&ts, NULL) != 0)
			perror("nanosleep");
		bad_sleep += early(start);

		sigprocmask(SIG_BLOCK, &mask, &old);
		alarms = 0;
		start = offset(i, repeats, tick);
		if (setitimer(ITIMER_REAL, &it, NULL) != 0)
			perror("setitimer");
		while (alarms == 0)
			sigsuspend(&old);
		bad_itimer += early(start);
		sigprocmask(SIG_SETMASK, &old, NULL);

		start = offset(i, repeats, tick);
		if (_lwp_park(CLOCK_MONOTONIC, 0, &ts, 0, NULL, NULL) != -1 ||
		    errno != ETIMEDOUT)
			perror("_lwp_park");
		bad_park += early(start);
	}

	printf("sleeptime %ld %ld %ld %lld\n", bad_sleep, bad_itimer, bad_park,
	    (long long) (worst / 1000));
	return bad_sleep + bad_itimer + bad_park != 0;
}
