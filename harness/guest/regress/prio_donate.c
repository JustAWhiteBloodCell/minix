/*
 * Check that a server runs with the priority of a caller of high priority
 * (priority donation, docs/amd64.md D14).
 *
 * PM runs in priority queue 4. The program sets its own nice value to
 * NICE_CALLER (queue 0) and starts BUSY_PER_CPU busy processes for each
 * CPU: then each CPU has one, also if the scheduler does not spread them
 * evenly. A busy
 * process sets its nice value to NICE_BUSY (queue 1, above PM), marks
 * itself ready in shared memory, and calculates without a stop. It does not
 * call a server, thus it does not wait for one.
 *
 * When all busy processes are ready, the program calls getpid(2) for
 * MEASURE_MS. Without donation, PM waits behind the busy process of its
 * CPU until the scheduler moves that process below PM: each quantum of the
 * busy process lowers it by one queue. Then a call takes some quanta. With
 * donation, PM runs at once with the priority of the caller. The longest
 * call must be at most MAX_CALL_MS.
 *
 * Usage: prio_donate
 */
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <err.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define NICE_BUSY	(-15)	/* queue 1 */
#define NICE_CALLER	(-20)	/* queue 0 */
#define MEASURE_MS	1000.0
#define MAX_START_MS	10000.0	/* the most time for the busy processes */
#define MAX_CALL_MS	20.0
#define MAX_CPUS	64
#define BUSY_PER_CPU	2

static double
now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

int
main(void)
{
	pid_t busy[MAX_CPUS * BUSY_PER_CPU];
	volatile int *ready;
	int mib[2] = { CTL_HW, HW_NCPU };
	int ncpu, nbusy, i, n, fail;
	size_t len = sizeof(ncpu);
	double start, t0, t1, longest = 0;
	long calls = 0;

	if (sysctl(mib, 2, &ncpu, &len, NULL, 0) != 0 || ncpu < 1)
		ncpu = 1;
	if (ncpu > MAX_CPUS)
		ncpu = MAX_CPUS;
	nbusy = ncpu * BUSY_PER_CPU;
	ready = mmap(NULL, sizeof(int) * nbusy, PROT_READ | PROT_WRITE,
	    MAP_SHARED | MAP_ANON, -1, 0);
	if (ready == MAP_FAILED)
		err(1, "mmap");

	if (setpriority(PRIO_PROCESS, 0, NICE_CALLER) != 0)
		err(1, "setpriority");
	for (i = 0; i < nbusy; i++) {
		ready[i] = 0;
		if ((busy[i] = fork()) == -1)
			err(1, "fork");
		if (busy[i] == 0) {
			if (setpriority(PRIO_PROCESS, 0, NICE_BUSY) != 0)
				err(1, "setpriority");
			ready[i] = 1;
			for (;;)
				;
		}
	}

	/* The calls let the busy processes run until they are ready. */
	start = now_ms();
	do {
		(void)getpid();
		for (i = n = 0; i < nbusy; i++)
			n += ready[i];
	} while (n < nbusy && now_ms() - start < MAX_START_MS);

	start = now_ms();
	do {
		t0 = now_ms();
		(void)getpid();
		t1 = now_ms();
		if (t1 - t0 > longest)
			longest = t1 - t0;
		calls++;
	} while (t1 - start < MEASURE_MS);

	for (i = 0; i < nbusy; i++)
		kill(busy[i], SIGKILL);
	while (wait(NULL) > 0)
		;

	fail = n < nbusy || longest > MAX_CALL_MS;
	printf("%s getpid with %d of %d busy processes of lower priority on %d "
	    "CPUs: longest call %.2f ms in %ld calls (at most %.0f ms)\n",
	    fail ? "FAIL" : "ok", n, nbusy, ncpu, longest, calls, MAX_CALL_MS);
	return fail;
}
