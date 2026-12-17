/*
 * Measure the wait for the big kernel lock of SMP under a load of system
 * calls on all CPUs.
 *
 * Usage: bklwait WORKERS CALLS
 *
 * The tool reads the lock counters of each CPU (sysctl minix.bkl), starts
 * WORKERS processes that each call getpid(2) CALLS times, waits for them,
 * and reads the counters again.
 *
 * Output: "bkl WAIT KERNEL CONTENDED ACQUIRES MILLISECONDS": the cycles
 * that all CPUs waited for the lock, the cycles that they ran in the kernel
 * with the lock, the acquisitions when another CPU had the lock, all
 * acquisitions, and the wall time of the workers.
 */
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <minix/sysctl.h>

#include <err.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define MAX_CPUS	64

struct totals {
	uint64_t wait, kernel, contended, acquires;
};

static void
read_bkl(struct totals *t)
{
	struct minix_bkl bkl[MAX_CPUS];
	int mib[2] = { CTL_MINIX, MINIX_BKL };
	size_t len = sizeof(bkl), i;

	if (sysctl(mib, 2, bkl, &len, NULL, 0) != 0)
		err(1, "sysctl minix.bkl");
	t->wait = t->kernel = t->contended = t->acquires = 0;
	for (i = 0; i < len / sizeof(bkl[0]); i++) {
		t->wait += bkl[i].mb_wait_cycles;
		t->kernel += bkl[i].mb_kernel_cycles;
		t->contended += bkl[i].mb_contended;
		t->acquires += bkl[i].mb_acquires;
	}
}

int
main(int argc, char **argv)
{
	struct totals before, after;
	struct timeval start, end;
	long workers, calls, i, j;
	int status, failed = 0;

	if (argc != 3)
		errx(2, "usage: bklwait WORKERS CALLS");
	workers = atol(argv[1]);
	calls = atol(argv[2]);

	read_bkl(&before);
	gettimeofday(&start, NULL);
	for (i = 0; i < workers; i++) {
		switch (fork()) {
		case -1:
			err(1, "fork");
		case 0:
			for (j = 0; j < calls; j++)
				(void)getpid();
			_exit(0);
		}
	}
	for (i = 0; i < workers; i++) {
		if (wait(&status) == -1 || !WIFEXITED(status) ||
		    WEXITSTATUS(status) != 0)
			failed = 1;
	}
	gettimeofday(&end, NULL);
	read_bkl(&after);

	printf("bkl %llu %llu %llu %llu %ld\n",
	    (unsigned long long)(after.wait - before.wait),
	    (unsigned long long)(after.kernel - before.kernel),
	    (unsigned long long)(after.contended - before.contended),
	    (unsigned long long)(after.acquires - before.acquires),
	    (long)((end.tv_sec - start.tv_sec) * 1000 +
	    (end.tv_usec - start.tv_usec) / 1000));
	return failed;
}
