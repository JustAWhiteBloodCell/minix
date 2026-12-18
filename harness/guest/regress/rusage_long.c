/*
 * getrusage(2) and clock(3) give the CPU time of a process that ran for
 * more than a few seconds.
 *
 * PM converts the clock ticks of the kernel to microseconds for
 * getrusage(2). With 1000 ticks in a second, ticks * 1000000 is more than
 * 2^32 after 4.3 seconds: a 32-bit product wraps, and ru_utime becomes
 * small again (posix test 75 then fails when its child gets more than 4.3
 * seconds of CPU time).
 *
 * clock(3) gives the CPU time in units of CLOCKS_PER_SEC, not in clock
 * ticks of the kernel.
 *
 * The test uses CPU for 5 seconds. ru_utime must not decrease while the
 * process runs. Then the test compares clock(3) with getrusage(2).
 */
#include <sys/resource.h>
#include <sys/time.h>

#include <stdio.h>
#include <time.h>

static int failures;

static void
check(int ok, const char *title)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static double
cpu_time(int user_only)
{
	struct rusage ru;

	if (getrusage(RUSAGE_SELF, &ru) != 0)
		return -1;
	return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6 + (user_only ?
	    0 : ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6);
}

int
main(void)
{
	volatile unsigned long n = 0;
	double last, now, cpu, ru;
	int i, ok;

	ok = 1;
	last = 0;
	for (;;) {
		for (i = 0; i < 1000000; i++)
			n++;
		now = cpu_time(1);
		if (now < last) {
			printf("ru_utime goes from %.3f s to %.3f s\n", last,
			    now);
			ok = 0;
			break;
		}
		if (now >= 5.0)
			break;
		last = now;
	}
	check(ok, "ru_utime of getrusage does not decrease during 5 seconds "
	    "of CPU time");

	ru = cpu_time(0);
	cpu = (double)clock() / CLOCKS_PER_SEC;
	if (!(cpu > ru - 0.1 && cpu < ru + 0.1))
		printf("clock: %.3f s, getrusage: %.3f s\n", cpu, ru);
	check(cpu > ru - 0.1 && cpu < ru + 0.1,
	    "clock gives the CPU time in units of CLOCKS_PER_SEC");
	return failures != 0;
}
