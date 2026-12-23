/*
 * Check that the calls to VFS of processes on all CPUs take at most
 * MAX_RATIO times as long as the same number of calls of one process.
 *
 * VFS handles the messages in the order in which the kernel gave them: a
 * thread of VFS that received a message waits until the threads with the
 * earlier messages took their tickets of the VFS lock (msg_wait() in
 * threads.c). Root cause of the issue: the thread spun on its CPU for this
 * wait. The thread with the earlier message can be on the same CPU, and
 * the kernel does not preempt a thread of VFS for another thread of VFS
 * with the same priority. Thus the earlier thread ran only when the spin
 * ended after its time limit: stat(2) calls of 4 processes took 20 to 40
 * times as long as the calls of one process. The thread must park after a
 * short spin.
 *
 * The program does STATS stat(2) calls in one process. Then one process for
 * each CPU does STATS calls, all at the same time. The program writes a
 * FAIL line if the second time is more than MAX_RATIO times the time that
 * one process needs for all these calls (the first time multiplied by the
 * number of processes). On 4 CPUs the ratio is approximately 2. The
 * issue occurs only in some boots: it depends on the CPUs of the threads of
 * VFS.
 *
 * A host that does not run all virtual CPUs of the node also makes a round slow.
 * This does not last, thus the check fails only if all ROUNDS rounds are slow.
 * In a boot with the issue, all rounds are slow.
 *
 * Usage: vfs_turn
 */
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define STATS		10000
#define ROUNDS		3
#define MAX_RATIO	4	/* of the time for the same calls in one process */

static double
now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static double
run(int n)
{
	struct stat sb;
	double start;
	int i, k;

	start = now();
	for (i = 0; i < n; i++) {
		if (fork() == 0) {
			alarm(120);
			for (k = 0; k < STATS; k++)
				(void)stat("/usr/include/stdio.h", &sb);
			_exit(0);
		}
	}
	while (wait(NULL) > 0)
		;
	return now() - start;
}

int
main(void)
{
	int ncpu;
	size_t len = sizeof(ncpu);
	double one, all;
	int round;

	if (sysctlbyname("hw.ncpu", &ncpu, &len, NULL, 0) != 0) {
		perror("hw.ncpu");
		return 1;
	}
	if (ncpu < 2) {
		printf("ok: skipped, 1 CPU\n");
		return 0;
	}
	alarm(300);
	(void)run(1);		/* the cache of the file system */
	for (round = 0; round < ROUNDS; round++) {
		one = run(1);
		all = run(ncpu);
		if (all <= one * ncpu * MAX_RATIO)
			break;
	}
	if (round == ROUNDS) {
		printf("FAIL: %d processes took %.2f s, %.1f times the time of "
		    "the same calls in one process (%.2f s for %d calls; at "
		    "most %d)\n", ncpu, all, all / (one * ncpu), one, STATS,
		    MAX_RATIO);
		return 1;
	}
	printf("ok: %d processes took %.2f s, %.1f times the time of the "
	    "same calls in one process (%.2f s for %d calls)\n", ncpu, all,
	    all / (one * ncpu), one, STATS);
	return 0;
}
