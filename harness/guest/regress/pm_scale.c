/*
 * Check that short calls to PM of processes on all CPUs do not wait for one
 * thread of PM.
 *
 * One process makes CALLS calls. Then one process for each CPU does the same,
 * all at the same time. If the calls run at the same time, each process needs
 * approximately the time of the one process. The kernel does a part of each call
 * with one lock, thus 4 processes need 3 times that time. The program writes a
 * FAIL line if the shortest time of all processes is more than MAX_RATIO times
 * the shortest time of the one process, for getpgid(2) or for sigprocmask(2).
 *
 * Root cause of the failure: PM had one thread, on one CPU. The calls of 4
 * processes needed 6 to 7 times the time of the calls of 1 process.
 */
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

#include <signal.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define CALLS		50000
#define ROUNDS		7	/* the host can do other work: use the best */
#define MAX_RATIO	4.5

static double
now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void
calls(int mask)
{
	sigset_t set;
	int i;

	(void)sigemptyset(&set);
	(void)sigaddset(&set, SIGUSR1);
	for (i = 0; i < CALLS; i++) {
		if (mask)
			(void)sigprocmask((i & 1) ? SIG_UNBLOCK : SIG_BLOCK,
			    &set, NULL);
		else
			(void)getpgid(0);
	}
}

static double
run(int n, int mask)
{
	double start = now();
	int i;

	for (i = 0; i < n; i++) {
		if (fork() == 0) {
			alarm(60);
			calls(mask);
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
	static const char *const names[] = { "getpgid", "sigprocmask" };
	double one, all, t;
	size_t len;
	int i, mask, ncpu, failed = 0;

	len = sizeof(ncpu);
	if (sysctlbyname("hw.ncpu", &ncpu, &len, NULL, 0) != 0) {
		perror("hw.ncpu");
		return 1;
	}
	if (ncpu < 4) {
		printf("ok: skipped, %d CPUs (the check needs 4)\n", ncpu);
		return 0;
	}
	for (mask = 0; mask < 2; mask++) {
		one = all = 1e9;
		for (i = 0; i < ROUNDS; i++) {
			if ((t = run(1, mask)) < one)
				one = t;
			if ((t = run(ncpu, mask)) < all)
				all = t;
		}
		printf("%s: %s: %d processes need %.1f times the time of one "
		    "process (%.0f ms, at most %.1f)\n",
		    all > one * MAX_RATIO ? "FAIL" : "ok", names[mask], ncpu,
		    all / one, one * 1e3, MAX_RATIO);
		if (all > one * MAX_RATIO)
			failed = 1;
	}
	return failed;
}
