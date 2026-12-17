/*
 * Check the CPU affinity of IPC with workers that calculate with the FPU
 * and make system calls.
 *
 * Usage: ipcaffinity WORKERS LOOPS EVERY
 *
 * Each worker calculates a sum of floating-point values. After each EVERY
 * values it calls getpid(2): then the kernel can move the worker to the
 * CPU of PM, and back. The FPU state of the worker must move with it. The
 * parent calculates the same sum without system calls, before it starts
 * the workers. Each worker compares its sum with that value.
 *
 * Output: "ok MILLISECONDS", the wall time from the start of the workers
 * until all of them stop. Exit status 1 if a sum is not correct.
 */
#include <sys/time.h>
#include <sys/wait.h>

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static double
sum(long loops, long every)
{
	volatile double x = 0.0;
	long i;

	for (i = 1; i <= loops; i++) {
		x += 1.0 / (double)i;
		x *= 1.0000001;
		if (every && i % every == 0)
			(void)getpid();
	}
	return x;
}

int
main(int argc, char **argv)
{
	struct timeval start, end;
	double expected;
	long loops, every;
	int i, workers, status, bad = 0;

	if (argc != 4) {
		fprintf(stderr, "usage: ipcaffinity WORKERS LOOPS EVERY\n");
		return 2;
	}
	workers = atoi(argv[1]);
	loops = atol(argv[2]);
	every = atol(argv[3]);
	expected = sum(loops, 0);

	gettimeofday(&start, NULL);
	for (i = 0; i < workers; i++) {
		pid_t pid = fork();

		if (pid == -1) {
			perror("fork");
			return 2;
		}
		if (pid == 0)
			_exit(sum(loops, every) == expected ? 0 : 1);
	}
	for (i = 0; i < workers; i++) {
		if (wait(&status) == -1 || !WIFEXITED(status) ||
		    WEXITSTATUS(status) != 0)
			bad++;
	}
	gettimeofday(&end, NULL);
	if (bad) {
		printf("bad: %d of %d workers have a wrong sum\n", bad, workers);
		return 1;
	}
	printf("ok %ld\n", (long)((end.tv_sec - start.tv_sec) * 1000 +
	    (end.tv_usec - start.tv_usec) / 1000));
	return 0;
}
