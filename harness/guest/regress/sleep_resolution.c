/*
 * Check that a short sleep or time-out ends soon after its time.
 *
 * The kernel ends a timer at a clock tick, and the servers add one tick to
 * a relative time-out, so that a time-out does not end early. Thus a
 * sleep of 1 ms takes between one and two ticks. With a tick of 16.7 ms
 * (60 Hz), it takes 17 to 33 ms: event loops that wait with a short
 * time-out (X, Qt, GLib) then react slowly. A tick of 1 ms (1000 Hz, as
 * FreeBSD) gives 1 to 2 ms.
 *
 * The program measures the mean time of nanosleep(2), select(2) and
 * poll(2) with a time-out of 1 ms. Each mean must be at most MAX_MS.
 *
 * Usage: sleep_resolution
 */
#include <sys/select.h>
#include <poll.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define ROUNDS	100
#define MAX_MS	4.0

static double
now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void
do_nanosleep(void)
{
	struct timespec ts = { 0, 1000000 };

	nanosleep(&ts, NULL);
}

static void
do_select(void)
{
	struct timeval tv = { 0, 1000 };

	select(0, NULL, NULL, NULL, &tv);
}

static void
do_poll(void)
{
	poll(NULL, 0, 1);
}

static int
measure(const char *name, void (*f)(void))
{
	double t;
	int i;

	t = now_ms();
	for (i = 0; i < ROUNDS; i++)
		f();
	t = (now_ms() - t) / ROUNDS;
	printf("%-10s 1 ms time-out: %.2f ms (at most %.1f ms)\n", name, t,
	    MAX_MS);
	return t <= MAX_MS ? 0 : 1;
}

int
main(void)
{
	int fail = 0;

	printf("clock ticks: %ld each second\n", sysconf(_SC_CLK_TCK));
	fail |= measure("nanosleep", do_nanosleep);
	fail |= measure("select", do_select);
	fail |= measure("poll", do_poll);
	return fail;
}
