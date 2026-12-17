/*
 * Check the clocks of the system when the 32-bit tick counter of the
 * kernel wraps.
 *
 * The kernel counts the clock ticks since the boot in a 32-bit clock_t. At
 * 1000 Hz the counter wraps after 49.7 days. The boot option tickbase=N
 * starts the counter at N, so that the wrap comes soon after the boot (as
 * INITIAL_JIFFIES of Linux). The program waits until the counter wraps,
 * then checks the times that PM computes from the counter:
 *
 *   1. The time of PM (PM_CLOCK_GETTIME) is the time of the time page.
 *   2. A wait with an absolute time-out (pthread_cond_timedwait, thus
 *      _lwp_park with TIMER_ABSTIME) ends at its time.
 *   3. stime(2) with the current time does not change the time.
 *
 *   4. clock_settime(2) can set the time back by a second. Then the real
 *      time of the kernel is less than its uptime, and the time page must
 *      give the difference as a negative value. This check does not need
 *      the wrap.
 *
 * Usage: tick_wrap MAX_SECONDS
 * MAX_SECONDS is the longest time to wait for the wrap.
 */
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <errno.h>
#include <lib.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int stime(time_t *);	/* in libc; no public header declares it */

#define MAX_DIFF	0.5	/* seconds */

static int failures;
static int hz;

/* The tick counter of the kernel: the uptime of the time page in ticks. */
static uint32_t
ticks(void)
{
	uint64_t ns;

	if (minix_timepage_uptime(&ns) != 0)
		return 0;
	return (uint32_t) (ns / 1000 * hz / 1000000);
}

static double
page_time(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static double
mono_time(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static double
pm_time(void)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_time.clk_id = CLOCK_REALTIME;
	if (_syscall(PM_PROC_NR, PM_CLOCK_GETTIME, &m) < 0)
		return -1;
	return m.m_pm_lc_time.sec + m.m_pm_lc_time.nsec / 1e9;
}

static void
check(int ok, const char *what, double value)
{
	printf("%s  %s (%.3f s)\n", ok ? "PASS" : "FAIL", what, value);
	if (!ok)
		failures++;
}

static void
check_pm_time(const char *when)
{
	char what[128];
	double diff = pm_time() - page_time();

	snprintf(what, sizeof(what), "%s: the time of PM is the time of the "
	    "time page", when);
	check(diff > -MAX_DIFF && diff < MAX_DIFF, what, diff);
}

/* Wait one second with an absolute time-out in a child. */
static void
check_abs_wait(void)
{
	pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
	struct timespec deadline;
	double start = page_time(), took;
	int status = -1, i;
	pid_t pid;

	if ((pid = fork()) == 0) {
		clock_gettime(CLOCK_REALTIME, &deadline);
		deadline.tv_sec += 1;
		pthread_mutex_lock(&lock);
		_exit(pthread_cond_timedwait(&cond, &lock, &deadline) ==
		    ETIMEDOUT ? 0 : 1);
	}
	for (i = 0; i < 50 && waitpid(pid, &status, WNOHANG) == 0; i++)
		usleep(100000);
	if (i == 50) {
		kill(pid, SIGKILL);
		waitpid(pid, &status, 0);
	}
	took = page_time() - start;
	check(WIFEXITED(status) && WEXITSTATUS(status) == 0 && took < 2,
	    "after the wrap: a wait with an absolute time-out of 1 s ends",
	    took);
}

static void
check_stime(void)
{
	time_t t = (time_t) page_time();
	double diff;

	if (stime(&t) != 0) {
		perror("stime");
		failures++;
		return;
	}
	diff = page_time() - t;
	check(diff > -MAX_DIFF && diff < 1 + MAX_DIFF, "after the wrap: "
	    "stime(2) with the current time keeps the time", diff);
}

static void
check_settime_back(void)
{
	struct timespec ts;
	double diff, want;

	clock_gettime(CLOCK_REALTIME, &ts);
	want = ts.tv_sec - 1 + ts.tv_nsec / 1e9;
	ts.tv_sec -= 1;
	if (clock_settime(CLOCK_REALTIME, &ts) != 0) {
		perror("clock_settime");
		failures++;
		return;
	}
	diff = page_time() - want;
	check(diff > -MAX_DIFF && diff < MAX_DIFF, "clock_settime(2) sets "
	    "the time back by 1 s", diff);
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += 1;
	clock_settime(CLOCK_REALTIME, &ts);
}

int
main(int argc, char **argv)
{
	int mib[2] = { CTL_KERN, KERN_CLOCKRATE };
	struct clockinfo ci;
	size_t len = sizeof(ci);
	uint32_t up;
	double end;

	if (sysctl(mib, 2, &ci, &len, NULL, 0) != 0) {
		perror("kern.clockrate");
		return 1;
	}
	hz = ci.hz;
	end = mono_time() + (argc > 1 ? atof(argv[1]) : 60);
	up = ticks();
	printf("tick counter: %lu\n", (unsigned long) up);
	if (up < 0x80000000UL) {
		printf("FAIL  the tick counter starts before the wrap "
		    "(boot option tickbase)\n");
		return 1;
	}
	check_pm_time("before the wrap");

	while ((up = ticks()) >= 0x80000000UL && mono_time() < end)
		usleep(100000);
	if (up >= 0x80000000UL) {
		printf("FAIL  the tick counter wraps\n");
		return 1;
	}
	printf("tick counter: %lu\n", (unsigned long) up);
	check_pm_time("after the wrap");
	check_abs_wait();
	check_stime();
	check_settime_back();
	return failures != 0;
}
