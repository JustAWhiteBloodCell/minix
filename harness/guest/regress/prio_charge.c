/*
 * Check that the CPU time that a server uses with the priority of a caller
 * counts against the quantum of the caller (priority donation,
 * docs/amd64.md D14).
 *
 * The program sets its nice value to NICE_CALLER (queue 0), starts one busy
 * process for each CPU with the nice value NICE_BUSY (queue 1), and reads a
 * file of FILE_SIZE bytes again and again for MEASURE_MS. VFS and the file
 * system do almost all of the work of a read, with the priority of the
 * program. If their time counts against the servers, the quantum of the
 * program does not end, the program stays in queue 0, and the busy
 * processes get no CPU. If their time counts against the program, the
 * scheduler moves the program below the busy processes each time its
 * quantum ends. The busy processes must get at least MIN_SHARE of the CPU
 * time.
 *
 * Usage: prio_charge
 */
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <err.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NICE_BUSY	(-15)	/* queue 1 */
#define NICE_CALLER	(-20)	/* queue 0 */
#define MEASURE_MS	2000.0
#define MIN_SHARE	0.2
#define MAX_CPUS	64
#define FILE_NAME	"/tmp/prio_charge.dat"
#define FILE_SIZE	(1024 * 1024)

static char buf[FILE_SIZE];

static double
now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static double
tv_ms(const struct timeval *tv)
{
	return tv->tv_sec * 1000.0 + tv->tv_usec / 1000.0;
}

int
main(void)
{
	pid_t busy[MAX_CPUS];
	struct rusage ru;
	int mib[2] = { CTL_HW, HW_NCPU };
	int ncpu, i, fd, fail;
	size_t len = sizeof(ncpu);
	double t0, t1, share;
	long reads = 0;

	memset(buf, 'x', sizeof(buf));
	fd = open(FILE_NAME, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (fd < 0 || write(fd, buf, sizeof(buf)) != sizeof(buf))
		err(1, "%s", FILE_NAME);
	unlink(FILE_NAME);
	if (pread(fd, buf, sizeof(buf), 0) != sizeof(buf))
		err(1, "pread");

	if (sysctl(mib, 2, &ncpu, &len, NULL, 0) != 0 || ncpu < 1)
		ncpu = 1;
	if (ncpu > MAX_CPUS)
		ncpu = MAX_CPUS;

	if (setpriority(PRIO_PROCESS, 0, NICE_CALLER) != 0)
		err(1, "setpriority");
	t0 = now_ms();
	for (i = 0; i < ncpu; i++) {
		if ((busy[i] = fork()) == -1)
			err(1, "fork");
		if (busy[i] == 0) {
			if (setpriority(PRIO_PROCESS, 0, NICE_BUSY) != 0)
				err(1, "setpriority");
			for (;;)
				;
		}
	}
	do {
		if (pread(fd, buf, sizeof(buf), 0) != sizeof(buf))
			err(1, "pread");
		reads++;
		t1 = now_ms();
	} while (t1 - t0 < MEASURE_MS);

	for (i = 0; i < ncpu; i++)
		kill(busy[i], SIGKILL);
	while (wait(NULL) > 0)
		;
	if (getrusage(RUSAGE_CHILDREN, &ru) != 0)
		err(1, "getrusage");

	share = (tv_ms(&ru.ru_utime) + tv_ms(&ru.ru_stime)) /
	    ((t1 - t0) * ncpu);
	fail = share < MIN_SHARE;
	printf("%s busy processes of lower priority got %.0f %% of the CPU "
	    "time while a process of high priority read a file %ld times "
	    "on %d CPUs (at least %.0f %%)\n", fail ? "FAIL" : "ok",
	    share * 100, reads, ncpu, MIN_SHARE * 100);
	return fail;
}
