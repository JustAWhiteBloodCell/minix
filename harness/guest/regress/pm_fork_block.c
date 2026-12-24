/*
 * Check that PM handles the calls of other processes during the fork(2) and the
 * exit of a large process.
 *
 * A child writes to MEGS megabytes of memory and then forks FORKS times. The
 * new processes end at once. During this time, this program calls getpgid(2) and
 * measures each call. One fork makes the page tables of the child, and one exit
 * releases them: VM needs milliseconds for each. A call that waits for one of
 * them is slow. A call is slow if it needs more than a quarter of the time of
 * a fork. On a busy host, the host stops the CPUs of the node, and this also
 * makes slow calls: thus the program also counts the slow calls in the same
 * time without forks. A round fails if the slow calls during the forks are
 * more than this count plus a quarter of the forks. The program writes a FAIL
 * line if ATTEMPTS rounds fail. Each defect below makes all rounds fail.
 *
 * Root causes of the failure: PM kept its lock while it waited for the reply of
 * VM to VM_FORK and VM_EXIT (2 slow calls for each fork). When this program had
 * CPU 0 as its home CPU, its call waited on CPU 0 while VM, which has one
 * thread there, did the fork, and other CPUs were idle (1 slow call for each
 * fork, without the idle push of the kernel).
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
#define ATTEMPTS	3
#define TIME_LIMIT	55	/* seconds; the harness stops a check after 60 */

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

/*
 * Do one round. Return 0 if it passes, 1 if the calls were slow, and 2 if the
 * round could not run.
 */
static int
fork_round(struct shared *sh, int last)
{
	static double slowest[FORKS * 4];
	const int n = FORKS * 4;
	double start, t, begin, end, limit;
	long calls = 0;
	int i, slow = 0, quiet = 0, excess, status;
	pid_t pid;

	memset(sh, 0, sizeof(*sh));
	memset(slowest, 0, sizeof(slowest));
	if ((pid = fork()) == 0) {
		alarm(TIME_LIMIT);
		large(sh);
	}
	while (!sh->ready) {
		if (waitpid(pid, &status, WNOHANG) == pid) {
			printf("FAIL: the large process ended\n");
			return 2;
		}
		usleep(1000);
	}
	/* Keep the slowest calls, in order: the limit is known at the end. */
	begin = now();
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
			return 2;
		}
	}
	end = now();
	(void)waitpid(pid, &status, 0);
	limit = sh->fork_time / 4;
	for (i = 0; i < n; i++)
		if (slowest[i] > limit)
			slow++;
	/*
	 * Count the slow calls in the same time without forks. These come from
	 * the host, which stops the CPUs of the node. Only the slow calls above
	 * this count come from the forks.
	 */
	end = now() + (end - begin);
	while ((start = now()) < end) {
		(void)getpgid(0);
		t = now() - start;
		if (t > limit)
			quiet++;
	}
	excess = slow - quiet;
	printf("%s: %d of %ld calls waited during %d forks, %d calls in the same "
	    "time without forks (a fork needs %.2f ms, the slowest call "
	    "%.2f ms)\n",
	    excess <= FORKS / 4 ? "ok" : last ? "FAIL" : "slow round",
	    slow, calls, FORKS, quiet, sh->fork_time * 1e3,
	    slowest[n - 1] * 1e3);
	return excess > FORKS / 4;
}

int
main(void)
{
	struct shared *sh;
	int attempt, r;

	sh = mmap(NULL, sizeof(*sh), PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_SHARED, -1, 0);
	if (sh == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	alarm(TIME_LIMIT);
	for (attempt = 1; attempt <= ATTEMPTS; attempt++) {
		r = fork_round(sh, attempt == ATTEMPTS);
		if (r == 0)
			return 0;
		if (r == 2)
			return 1;
	}
	return 1;
}
