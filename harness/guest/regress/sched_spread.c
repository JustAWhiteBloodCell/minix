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
 * After WARMUP seconds, each CPU must run one busy process. Then, in the next
 * MEASURE seconds, no CPU is idle for more than MAX_IDLE of its clock ticks
 * (kern.cp_time). If two busy processes share one CPU, a different CPU is
 * idle.
 *
 * The check uses the idle part of the ticks of each CPU, not the CPU time of
 * the processes: on a busy host, the host stops the CPUs of the node, and the
 * processes get less CPU time also when each one has its own CPU.
 *
 * The user time of a process is field 8 of /proc/PID/psinfo, in ticks.
 *
 * Usage: sched_spread
 */
#include <sys/param.h>
#include <sys/sched.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define WARMUP		3	/* seconds for the scheduler to move processes */
#define MEASURE		3	/* seconds */
#define MAX_IDLE	0.25
#define SLEEPERS	8	/* sleeping processes for each CPU */

/* Get the clock ticks of each CPU. Return 0 on success. */
static int
cpu_ticks(uint64_t ticks[][CPUSTATES], int ncpu)
{
	int mib[2] = { CTL_KERN, KERN_CP_TIME };
	size_t len = ncpu * sizeof(ticks[0]);

	return sysctl(mib, 2, ticks, &len, NULL, 0);
}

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
	static uint64_t c0[MAXCPUS][CPUSTATES], c1[MAXCPUS][CPUSTATES];
	int i, j, ncpu, nsleep, fail = 0;
	size_t len = sizeof(ncpu);
	long *t0, *t1;
	uint64_t all;
	double idle;
	pid_t *pid, *sleeper;

	if (sysctl(mib, 2, &ncpu, &len, NULL, 0) != 0 || ncpu < 1)
		ncpu = 1;
	if (ncpu > MAXCPUS)
		ncpu = MAXCPUS;
	nsleep = SLEEPERS * ncpu;
	pid = calloc(ncpu, sizeof(*pid));
	t0 = calloc(ncpu, sizeof(*t0));
	t1 = calloc(ncpu, sizeof(*t1));
	sleeper = calloc(nsleep, sizeof(*sleeper));
	if (pid == NULL || t0 == NULL || t1 == NULL || sleeper == NULL)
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
	if (cpu_ticks(c0, ncpu) != 0) {
		perror("kern.cp_time");
		fail = 1;
	}
	sleep(MEASURE);
	if (cpu_ticks(c1, ncpu) != 0)
		fail = 1;
	for (i = 0; i < ncpu; i++) {
		t1[i] = user_ticks(pid[i]);
		printf("process %d: %ld ticks\n", i, t1[i] - t0[i]);
	}
	for (i = 0; i < ncpu; i++) {
		for (all = 0, j = 0; j < CPUSTATES; j++)
			all += c1[i][j] - c0[i][j];
		idle = all ? (double)(c1[i][CP_IDLE] - c0[i][CP_IDLE]) / all : 1;
		printf("CPU %d: idle %.2f of %llu ticks\n", i, idle,
		    (unsigned long long)all);
		if (idle > MAX_IDLE)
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
	printf("%s: %d CPUs; each CPU is idle for at most %.2f of its ticks\n",
	    fail ? "FAIL" : "ok", ncpu, MAX_IDLE);
	return fail;
}
