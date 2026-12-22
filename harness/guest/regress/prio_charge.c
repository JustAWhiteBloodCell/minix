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
 * The program does this two times. In the first case the program is in
 * queue 0 and the busy processes are in queue 1: the program has a higher
 * priority than VFS and MFS (queue 5), thus they run with its priority.
 * In the second case the program is in queue 5 and the busy processes are
 * in queue 7: VFS and MFS keep their own priority. Their time must count
 * against the quantum of the program also then. Root cause of an issue:
 * the kernel charged the time of a server to its caller only while the
 * server ran with a priority higher than its own (charged_proc()), thus in
 * the second case the busy processes got no CPU time.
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

/* The nice values of the program and of the busy processes. */
static const struct {
	int caller, busy;
} cases[] = {
	{ -20, -15 },		/* queues 0 and 1 */
	{ -5, 0 },		/* queues 5 and 7 */
};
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

/*
 * Measure one case in this process: start the busy processes, read the
 * file for MEASURE_MS, and return 1 if the busy processes got too little
 * CPU time.
 */
static int
measure(int fd, int ncpu, int nice_caller, int nice_busy)
{
	pid_t busy[MAX_CPUS];
	struct rusage ru;
	double t0, t1, share;
	long reads = 0;
	int i, fail;

	if (setpriority(PRIO_PROCESS, 0, nice_caller) != 0)
		err(1, "setpriority");
	t0 = now_ms();
	for (i = 0; i < ncpu; i++) {
		if ((busy[i] = fork()) == -1)
			err(1, "fork");
		if (busy[i] == 0) {
			if (setpriority(PRIO_PROCESS, 0, nice_busy) != 0)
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
	printf("%s busy processes (nice %d) got %.0f %% of the CPU time while "
	    "a process of higher priority (nice %d) read a file %ld times "
	    "on %d CPUs (at least %.0f %%)\n", fail ? "FAIL" : "ok",
	    nice_busy, share * 100, nice_caller, reads, ncpu, MIN_SHARE * 100);
	return fail;
}

int
main(void)
{
	int mib[2] = { CTL_HW, HW_NCPU };
	int ncpu, c, fd, status, fail = 0;
	size_t len = sizeof(ncpu);
	pid_t pid;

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

	/* Each case in a new process: its own priority and child times. */
	for (c = 0; c < (int)(sizeof(cases) / sizeof(cases[0])); c++) {
		fflush(stdout);
		if ((pid = fork()) == -1)
			err(1, "fork");
		if (pid == 0)
			_exit(measure(fd, ncpu, cases[c].caller, cases[c].busy));
		if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
		    WEXITSTATUS(status) != 0)
			fail = 1;
	}
	return fail;
}
