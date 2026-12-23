/*
 * Check that PM handles the calls of other processes during the fork(2) and the
 * exit of a large process.
 *
 * A child writes to MEGS megabytes of memory and then forks FORKS times. The
 * new processes end at once. During this time, this program calls getpgid(2) and
 * measures each call. One fork makes the page tables of the child, and one exit
 * releases them: VM needs milliseconds for each. A call that waits for one of
 * them is slow. The program writes a FAIL line if the calls that needed more
 * than a quarter of the time of a fork are more than a quarter of the forks.
 *
 * Root cause of the failure: PM kept its lock while it waited for the reply of
 * VM to VM_FORK and VM_EXIT.
 */
#include <sys/mman.h>
#include <sys/wait.h>

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MEGS		512
#define FORKS		40
#define TIME_LIMIT	100	/* seconds */

struct shared {
	volatile int	ready, done;
	volatile double	fork_time;	/* the shortest fork(2) */
};

static double
now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void
large(struct shared *sh)
{
	double start, t, best = 1e9;
	char *mem;
	pid_t pid;
	int i;

	mem = mmap(NULL, (size_t)MEGS << 20, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	if (mem == MAP_FAILED) {
		perror("mmap");
		_exit(1);
	}
	memset(mem, 1, (size_t)MEGS << 20);
	sh->ready = 1;
	for (i = 0; i < FORKS; i++) {
		start = now();
		if ((pid = fork()) == 0)
			_exit(0);
		t = now() - start;
		if (pid < 0) {
			perror("fork");
			_exit(1);
		}
		if (t < best)
			best = t;
		if (waitpid(pid, NULL, 0) != pid)
			_exit(1);
	}
	sh->fork_time = best;
	sh->done = 1;
	_exit(0);
}

int
main(void)
{
	static double slowest[FORKS * 4];
	const int n = FORKS * 4;
	struct shared *sh;
	double start, t;
	long calls = 0;
	int i, slow = 0, status;
	pid_t pid;

	sh = mmap(NULL, sizeof(*sh), PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_SHARED, -1, 0);
	if (sh == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	alarm(TIME_LIMIT);
	if ((pid = fork()) == 0) {
		alarm(TIME_LIMIT);
		large(sh);
	}
	while (!sh->ready) {
		if (waitpid(pid, &status, WNOHANG) == pid) {
			printf("FAIL: the large process ended\n");
			return 1;
		}
		usleep(1000);
	}
	/* Keep the slowest calls, in order: the limit is known at the end. */
	while (!sh->done) {
		start = now();
		(void)getpgid(0);
		t = now() - start;
		calls++;
		for (i = 0; i + 1 < n && t > slowest[i + 1]; i++)
			slowest[i] = slowest[i + 1];
		if (t > slowest[i])
			slowest[i] = t;
		if ((calls & 1023) == 0 &&
		    waitpid(pid, &status, WNOHANG) == pid && !sh->done) {
			printf("FAIL: the large process ended\n");
			return 1;
		}
	}
	for (i = 0; i < n; i++)
		if (slowest[i] > sh->fork_time / 4)
			slow++;
	printf("%s: %d of %ld calls waited during %d forks (a fork needs "
	    "%.2f ms, the slowest call %.2f ms)\n",
	    slow > FORKS / 4 ? "FAIL" : "ok", slow, calls, FORKS,
	    sh->fork_time * 1e3, slowest[n - 1] * 1e3);
	return slow > FORKS / 4;
}
