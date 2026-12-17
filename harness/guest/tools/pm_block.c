/*
 * Measure the time of a short call to PM (getppid(2)) while another
 * process with a large address space forks and waits for its child again
 * and again (docs/amd64.md, D13). The program prints the longest call
 * without the forks and with the forks, and the forks each second.
 *
 * Usage: pm_block [MB]	(the memory of the forking process; default 256)
 */
#include <sys/mman.h>
#include <sys/wait.h>
#include <err.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static double measure(double ms, long *calls)
{
	double s = now_ms(), t0, t1, longest = 0;
	*calls = 0;
	do {
		t0 = now_ms(); (void)getppid(); t1 = now_ms();
		if (t1 - t0 > longest) longest = t1 - t0;
		(*calls)++;
	} while (t1 - s < ms);
	return longest;
}

int main(int argc, char **argv)
{
	int mb = argc > 1 ? atoi(argv[1]) : 256;
	volatile int *forks;
	pid_t forker;
	long calls;
	double base, busy;

	forks = mmap(NULL, 4096, PROT_READ|PROT_WRITE, MAP_SHARED|MAP_ANON, -1, 0);
	*forks = 0;
	base = measure(1000, &calls);
	printf("alone: longest getppid %.3f ms in %ld calls\n", base, calls);
	if ((forker = fork()) == 0) {
		char *p = malloc((size_t)mb << 20);
		if (p == NULL) err(1, "malloc");
		memset(p, 1, (size_t)mb << 20);
		*forks = 1;
		for (;;) {
			pid_t c = fork();
			if (c == -1) err(1, "fork");
			if (c == 0) _exit(0);
			waitpid(c, NULL, 0);
			(*forks)++;
		}
	}
	while (*forks < 2) usleep(10000);
	{ int f0 = *forks; double t = now_ms();
	busy = measure(2000, &calls);
	printf("forks of %d MB: longest getppid %.3f ms in %ld calls, %.1f forks/s\n",
	    mb, busy, calls, (*forks - f0) / ((now_ms() - t) / 1000)); }
	kill(forker, SIGKILL);
	waitpid(forker, NULL, 0);
	return 0;
}
