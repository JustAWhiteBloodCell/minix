/*
 * Check that the scheduler spreads busy processes over the CPUs.
 *
 * The scheduler (minix/servers/sched) selects a CPU for a process when the
 * process starts: the CPU with the fewest user processes. Sleeping
 * processes are in this count. Thus, when sleeping processes stop on one
 * CPU, new processes go to that CPU, also if they are busy.
 *
 * The program makes this state. It starts SLEEPERS sleeping processes for
 * each CPU. A CPU gets the next process when it has the fewest, thus the
 * last sleepers go to the CPUs in turn, and the sleepers with the same
 * index modulo the number of CPUs are on the same CPU. The program stops
 * half of the last sleepers of one CPU, then starts one busy process for
 * each CPU. The busy processes all go to that CPU.
 *
 * The scheduler must move busy processes to idle CPUs (balance_queues()).
 * After WARMUP seconds, each CPU must run one busy process: then each
 * process gets at least MIN_SHARE of a CPU in the next MEASURE seconds.
 * If two busy processes share one CPU, each gets half of it.
 *
 * The user time of a process is field 8 of /proc/PID/psinfo, in ticks.
 *
 * Usage: sched_spread
 */
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define WARMUP		3	/* seconds for the scheduler to move processes */
#define MEASURE		3	/* seconds */
#define MIN_SHARE	0.8
#define SLEEPERS	8	/* sleeping processes for each CPU */

static long
user_ticks(pid_t pid)
{
	char path[64], buf[256], name[64], type, state;
	int fd, n, version, endpt, blocked, prio;
	unsigned long utime;

	snprintf(path, sizeof(path), "/proc/%d/psinfo", (int)pid);
	if ((fd = open(path, O_RDONLY)) < 0)
		return -1;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = '\0';
	if (sscanf(buf, "%d %c %d %63s %c %d %d %lu", &version, &type, &endpt,
	    name, &state, &blocked, &prio, &utime) != 8)
		return -1;
	return (long)utime;
}

int
main(void)
{
	int mib[2] = { CTL_HW, HW_NCPU };
	int i, ncpu, nsleep, fail = 0;
	size_t len = sizeof(ncpu);
	long hz = sysconf(_SC_CLK_TCK), *t0;
	double share;
	pid_t *pid, *sleeper;

	if (sysctl(mib, 2, &ncpu, &len, NULL, 0) != 0 || ncpu < 1)
		ncpu = 1;
	nsleep = SLEEPERS * ncpu;
	pid = calloc(ncpu, sizeof(*pid));
	t0 = calloc(ncpu, sizeof(*t0));
	sleeper = calloc(nsleep, sizeof(*sleeper));
	if (pid == NULL || t0 == NULL || sleeper == NULL)
		return 2;

	for (i = 0; i < nsleep; i++) {
		if ((sleeper[i] = fork()) == 0)
			for (;;)
				pause();
	}
	for (i = nsleep / 2; i < nsleep; i += ncpu) {
		kill(sleeper[i], SIGKILL);
		waitpid(sleeper[i], NULL, 0);
		sleeper[i] = 0;
	}
	for (i = 0; i < ncpu; i++) {
		if ((pid[i] = fork()) == 0)
			for (;;)
				;
	}
	sleep(WARMUP);
	for (i = 0; i < ncpu; i++)
		t0[i] = user_ticks(pid[i]);
	sleep(MEASURE);
	for (i = 0; i < ncpu; i++) {
		share = (double)(user_ticks(pid[i]) - t0[i]) / (hz * MEASURE);
		printf("process %d: %.2f of a CPU\n", i, share);
		if (t0[i] < 0 || share < MIN_SHARE)
			fail = 1;
	}
	for (i = 0; i < ncpu; i++) {
		kill(pid[i], SIGKILL);
		waitpid(pid[i], NULL, 0);
	}
	for (i = 0; i < nsleep; i++) {
		if (sleeper[i] != 0) {
			kill(sleeper[i], SIGKILL);
			waitpid(sleeper[i], NULL, 0);
		}
	}
	printf("%d CPUs; each busy process must get at least %.2f of a "
	    "CPU\n", ncpu, MIN_SHARE);
	return fail;
}
