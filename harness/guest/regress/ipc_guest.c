/*
 * Check that IPC affinity moves at most one user process to the CPU of a
 * server (docs/service-threads.md, follow_server() in the kernel).
 *
 * IPC affinity moves a user process that waits for the reply of a server on
 * a different CPU to the CPU of the server, if no other user process uses
 * that CPU. Root cause of the issue: the kernel saw only the user processes
 * that ran or were ready on that CPU. A process that IPC affinity moved
 * there earlier waits for a server for most of its time, thus the kernel
 * did not see it, and moved each caller to the boot CPU. All processes that
 * made system calls then shared the boot CPU with the services, and a
 * parallel compile with 4 jobs took 4 times as long as with 1 job.
 *
 * A process that waits a long time (for example a shell in wait(2)) does
 * not use the CPU. It must not keep the place of the guest: else the
 * process that makes the calls stays on a different CPU.
 *
 * Check 1: the program starts one child for each CPU but one. Each child
 * makes getpid(2) calls to PM for 2 seconds. The parent reads the CPU and
 * the home CPU of each child (sysctl MINIX_PROC PROC_DATA) many times. A
 * child on a CPU that is not its home CPU is a guest of that CPU. The
 * program writes a FAIL line if a CPU has two or more guests in more than
 * 10 % of the samples.
 *
 * Check 2: the parent first waits in waitpid(2) for one child for 1
 * second; meanwhile a second child makes getpid(2) calls. A third child
 * reads the CPU of the second child many times. The program writes a FAIL
 * line if the second child is on the CPU of PM (the boot CPU, PM_CPU) in
 * less than half of the samples.
 *
 * Usage: ipc_guest
 */
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

#include <minix/sysctl.h>

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define MAX_CHILDREN	16
#define RUN_SECONDS	2
#define PM_CPU		0	/* the system services run on the boot CPU */

static void
calls(int seconds)
{
	time_t end;

	alarm(seconds + 10);
	end = time(NULL) + seconds;
	while (time(NULL) < end)
		(void)getpid();
	_exit(0);
}

static int
proc_cpus(pid_t pid, int *cpu, int *home)
{
	struct minix_proc_data d;
	size_t len = sizeof(d);
	int mib[4] = { CTL_MINIX, MINIX_PROC, PROC_DATA, pid };

	if (sysctl(mib, 4, &d, &len, NULL, 0) != 0)
		return -1;
	*cpu = (int)d.mpd_cpu;
	*home = (int)d.mpd_home_cpu;
	return 0;
}

/* Check 2. Return the number of failures. */
static int
check_waiter(void)
{
	pid_t sleeper, caller, watcher;
	int cpu, home, samples = 0, on_pm = 0, status;
	time_t end;

	if ((sleeper = fork()) == -1) {
		perror("fork");
		return 1;
	}
	if (sleeper == 0) {
		alarm(10);
		sleep(RUN_SECONDS + 1);
		_exit(0);
	}
	if ((caller = fork()) == -1) {
		perror("fork");
		return 1;
	}
	if (caller == 0)
		calls(RUN_SECONDS);
	if ((watcher = fork()) == -1) {
		perror("fork");
		return 1;
	}
	if (watcher == 0) {
		/* The parent waits in waitpid(2); this process samples. */
		alarm(RUN_SECONDS + 10);
		usleep(300000);
		end = time(NULL) + RUN_SECONDS - 1;
		while (time(NULL) < end) {
			if (proc_cpus(caller, &cpu, &home) == 0) {
				samples++;
				if (cpu == PM_CPU)
					on_pm++;
			}
			usleep(1000);
		}
		if (samples == 0 || on_pm * 2 < samples) {
			printf("FAIL: a process that calls PM was on the CPU "
			    "of PM in %d of %d samples, while its parent "
			    "waited\n", on_pm, samples);
			_exit(1);
		}
		printf("ok: a process that calls PM was on the CPU of PM in "
		    "%d of %d samples, while its parent waited\n", on_pm,
		    samples);
		_exit(0);
	}
	waitpid(sleeper, &status, 0);
	waitpid(caller, &status, 0);
	waitpid(watcher, &status, 0);
	return !WIFEXITED(status) || WEXITSTATUS(status) != 0;
}

int
main(void)
{
	pid_t pids[MAX_CHILDREN];
	int ncpu, n, i, c, cpu, home, guests[MAXCPUS], status;
	int samples = 0, crowded = 0, most = 0, failed = 0;
	size_t len = sizeof(ncpu);
	time_t end;

	if (sysctlbyname("hw.ncpu", &ncpu, &len, NULL, 0) != 0) {
		perror("hw.ncpu");
		return 1;
	}
	if (ncpu < 3) {
		printf("ok: skipped, %d CPUs (the check needs 3)\n", ncpu);
		return 0;
	}
	n = ncpu - 1;
	if (n > MAX_CHILDREN)
		n = MAX_CHILDREN;
	for (i = 0; i < n; i++) {
		if ((pids[i] = fork()) == -1) {
			perror("fork");
			return 1;
		}
		if (pids[i] == 0)
			calls(RUN_SECONDS);
	}
	alarm(RUN_SECONDS + 20);
	usleep(200000);
	end = time(NULL) + RUN_SECONDS - 1;
	while (time(NULL) < end) {
		for (c = 0; c < ncpu && c < MAXCPUS; c++)
			guests[c] = 0;
		for (i = 0; i < n; i++)
			if (proc_cpus(pids[i], &cpu, &home) == 0 &&
			    cpu != home && cpu >= 0 && cpu < ncpu &&
			    cpu < MAXCPUS)
				guests[cpu]++;
		samples++;
		for (c = 0; c < ncpu && c < MAXCPUS; c++) {
			if (guests[c] > most)
				most = guests[c];
			if (guests[c] >= 2) {
				crowded++;
				break;
			}
		}
		usleep(1000);
	}
	for (i = 0; i < n; i++)
		waitpid(pids[i], &status, 0);
	if (samples == 0 || crowded * 10 > samples) {
		printf("FAIL: a CPU had two or more guests in %d of %d samples "
		    "(at most %d guests, %d children)\n", crowded, samples,
		    most, n);
		failed++;
	} else
		printf("ok: a CPU had two or more guests in %d of %d samples "
		    "(%d children)\n", crowded, samples, n);
	failed += check_waiter();
	return failed != 0;
}
