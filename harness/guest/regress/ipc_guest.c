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
 * makes sysctl(3) calls to MIB for 2 seconds. MIB is a server with one
 * thread: the kernel moves no caller to a server whose threads run on all
 * CPUs. The parent reads the CPU and the home CPU of each child (sysctl
 * MINIX_PROC PROC_DATA) many times. A child on a CPU that is not its home CPU
 * is a guest of that CPU. The program writes a FAIL line if a CPU has two or
 * more guests in more than 10 % of the samples.
 *
 * Check 2: a child whose home CPU is not the CPU of MIB calls MIB, thus it
 * becomes the guest of the CPU of MIB. Then it sleeps, and a second such
 * child calls MIB for 2 seconds. The program writes a FAIL line if one of the
 * two children is on the CPU of MIB in less than half of the samples of its
 * calls. MIB can run on any CPU, so each sample also reads the CPU of MIB.
 *
 * Usage: ipc_guest
 */
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

#include <minix/com.h>
#include <minix/sysctl.h>

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define MAX_CHILDREN	16
#define RUN_SECONDS	2
#define MAX_BOOT_PID	100	/* the boot services have low PIDs */
#define SAMPLE_US	50000	/* longer than a guest keeps its place without
				 * a call (GUEST_IDLE_TICKS in the kernel) */
#define TABLE_AGE_US	30000	/* the service mib reads the process table once
				 * in a clock tick: before that, it does not
				 * know a new process */

static pid_t mib_pid;

static void
calls(double seconds)
{
	struct timespec start, now;
	int name[2] = { CTL_KERN, KERN_OSREV }, rev;
	size_t len;

	alarm((unsigned)seconds + 10);
	clock_gettime(CLOCK_MONOTONIC, &start);
	do {
		len = sizeof(rev);
		(void)sysctl(name, 2, &rev, &len, NULL, 0);
		clock_gettime(CLOCK_MONOTONIC, &now);
	} while ((now.tv_sec - start.tv_sec) +
	    (now.tv_nsec - start.tv_nsec) / 1e9 < seconds);
}

static int
proc_data(pid_t pid, struct minix_proc_data *d)
{
	size_t len = sizeof(*d);
	int mib[4] = { CTL_MINIX, MINIX_PROC, PROC_DATA, pid };

	return sysctl(mib, 4, d, &len, NULL, 0);
}

static int
proc_cpus(pid_t pid, int *cpu, int *home)
{
	struct minix_proc_data d;

	if (proc_data(pid, &d) != 0)
		return -1;
	*cpu = (int)d.mpd_cpu;
	*home = (int)d.mpd_home_cpu;
	return 0;
}

/* Return the PID of MIB, or -1. */
static pid_t
find_mib(void)
{
	struct minix_proc_data d;
	pid_t pid;

	for (pid = 1; pid <= MAX_BOOT_PID; pid++)
		if (proc_data(pid, &d) == 0 && d.mpd_endpoint == MIB_PROC_NR)
			return pid;
	return -1;
}

/*
 * Start a child that calls MIB for the given time and then sleeps. Its home
 * CPU is not the CPU of MIB: the scheduler gives a new process the CPU with
 * the fewest processes, so a child with the wrong home CPU stays stopped to
 * keep its place, and the next child gets a different CPU. Put the children
 * in pids, and return the number of children, or -1. The last one is the
 * child that runs.
 */
static int
start_caller(double seconds, pid_t *pids, int n)
{
	int cpu, home, mib_cpu, mib_home, status;

	while (n < MAX_CHILDREN) {
		if ((pids[n] = fork()) == -1) {
			perror("fork");
			break;
		}
		if (pids[n] == 0) {
			alarm(20);
			raise(SIGSTOP);
			calls(seconds);
			alarm(20);
			pause();
			_exit(0);
		}
		n++;
		if (waitpid(pids[n - 1], &status, WUNTRACED) == -1 ||
		    !WIFSTOPPED(status))
			break;
		usleep(TABLE_AGE_US);
		if (proc_cpus(pids[n - 1], &cpu, &home) != 0 ||
		    proc_cpus(mib_pid, &mib_cpu, &mib_home) != 0)
			break;
		if (home != mib_cpu) {
			kill(pids[n - 1], SIGCONT);
			return n;
		}
	}
	while (n > 0) {
		kill(pids[--n], SIGKILL);
		waitpid(pids[n], &status, 0);
	}
	return -1;
}

/*
 * Sample the CPU of a child of start_caller() for the given time. Return the
 * number of failures. The samples are calls to MIB too, thus this process can
 * become the guest of the CPU of MIB. The time between two samples is so long
 * that this process loses the place again.
 */
static int
check_on_mib(pid_t pid, double seconds, const char *what)
{
	int i, cpu, home, mib_cpu, mib_home, samples = 0, on_mib = 0, failed;

	for (i = 0; i < seconds * 1e6 / SAMPLE_US; i++) {
		usleep(SAMPLE_US);
		if (proc_cpus(pid, &cpu, &home) == 0 &&
		    proc_cpus(mib_pid, &mib_cpu, &mib_home) == 0 &&
		    home != mib_cpu) {
			samples++;
			if (cpu == mib_cpu)
				on_mib++;
		}
	}
	failed = samples == 0 || on_mib * 2 < samples;
	printf("%s: %s was on the CPU of MIB in %d of %d samples\n",
	    failed ? "FAIL" : "ok", what, on_mib, samples);
	return failed;
}

/* Check 2. Return the number of failures. */
static int
check_waiter(void)
{
	pid_t pids[MAX_CHILDREN];
	int n, m, status, failed = 0;

	if ((n = start_caller(1.5, pids, 0)) == -1) {
		printf("FAIL: no child with a home CPU other than that of MIB\n");
		return 1;
	}
	usleep(100000);
	failed += check_on_mib(pids[n - 1], 1.0, "the first caller of MIB");
	sleep(1);
	if ((m = start_caller(RUN_SECONDS, pids, n)) == -1) {
		printf("FAIL: no second child with a home CPU other than that "
		    "of MIB\n");
		return failed + 1;
	}
	usleep(100000);
	failed += check_on_mib(pids[m - 1], RUN_SECONDS / 2.0,
	    "a caller of MIB, while the first one sleeps,");
	while (m > 0) {
		kill(pids[--m], SIGKILL);
		waitpid(pids[m], &status, 0);
	}
	return failed;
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
	if ((mib_pid = find_mib()) == -1) {
		printf("FAIL: MIB is not in the process table\n");
		return 1;
	}
	n = ncpu - 1;
	if (n > MAX_CHILDREN)
		n = MAX_CHILDREN;
	for (i = 0; i < n; i++) {
		if ((pids[i] = fork()) == -1) {
			perror("fork");
			return 1;
		}
		if (pids[i] == 0) {
			calls(RUN_SECONDS);
			_exit(0);
		}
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
