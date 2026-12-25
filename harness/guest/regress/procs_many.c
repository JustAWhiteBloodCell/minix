/*
 * The system holds 2500 processes at the same time.
 *
 * Root cause: the kernel and the servers had tables of 1024 process slots
 * (NR_PROCS), for all processes and all threads together. A fork(2) after
 * the last free slot gave EAGAIN, thus a desktop with many programs and
 * threads, or a parallel build, stopped at approximately 1000 processes.
 * FreeBSD and Linux permit tens of thousands.
 */
#include <sys/wait.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define NPROCS	2500

static pid_t pids[NPROCS];

int
main(void)
{
	int p[2], i, n, failures = 0;
	char c;

	alarm(300);
	if (pipe(p) != 0) {
		printf("FAIL: pipe (errno %d)\n", errno);
		return 1;
	}

	for (n = 0; n < NPROCS; n++) {
		if ((pids[n] = fork()) < 0)
			break;
		if (pids[n] == 0) {
			/* The child waits until the parent closes the pipe. */
			close(p[1]);
			(void)read(p[0], &c, 1);
			_exit(0);
		}
	}
	if (n != NPROCS) {
		printf("FAIL: fork of process %d of %d (errno %d)\n", n + 1,
		    NPROCS, errno);
		failures++;
	}

	/* The end of the pipe ends all children. */
	close(p[1]);
	for (i = 0; i < n; i++) {
		int status;

		if (waitpid(pids[i], &status, 0) != pids[i] ||
		    !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			printf("FAIL: child %d did not end correctly\n", i);
			failures++;
			break;
		}
	}

	if (failures == 0)
		printf("procs_many: %d processes at the same time\n", n);
	return failures ? 1 : 0;
}
