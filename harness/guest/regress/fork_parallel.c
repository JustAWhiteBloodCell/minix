/*
 * fork_parallel SECONDS: 4 processes fork, and the children exit at once, for
 * SECONDS seconds. Each parent checks the exit status of each child.
 *
 * Root cause of the defect that this checks: PM does the VM part of fork(2) and
 * of an exit without its lock, so more than one PM slot (the leader and its
 * threads) can wait for a reply from VM. With VM threads (vm_threads=4), the
 * kernel gave a reply from VM to a PM thread even when the leader of PM waited
 * for exactly that reply (rwait_pick()). PM then got the reply of a different
 * request: do_fork() got the endpoint 0 for the child, and VFS stopped with
 * "forking on top of in-use child". PM now stops at once if the endpoint of the
 * child does not have the slot that PM gave.
 */
#include <sys/wait.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define NPROCS	4
#define STATUS	7

static int run(time_t end)
{
	int status, forks = 0;
	pid_t pid, w;

	while (time(NULL) < end) {
		if ((pid = fork()) < 0) {
			if (errno == EAGAIN)
				continue;
			printf("FAIL: fork: errno %d\n", errno);
			return 1;
		}
		if (pid == 0)
			_exit(STATUS);
		if ((w = waitpid(pid, &status, 0)) != pid) {
			printf("FAIL: waitpid gave %d for %d\n", (int)w, (int)pid);
			return 1;
		}
		if (!WIFEXITED(status) || WEXITSTATUS(status) != STATUS) {
			printf("FAIL: status 0x%x of child %d\n", status, (int)pid);
			return 1;
		}
		forks++;
	}
	return forks == 0;
}

int main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 10, i, status, failed = 0;
	time_t end = time(NULL) + seconds;
	pid_t pid;

	alarm(seconds + 60);
	for (i = 0; i < NPROCS; i++) {
		if ((pid = fork()) < 0) {
			printf("FAIL: fork of worker %d\n", i);
			return 1;
		}
		if (pid == 0)
			_exit(run(end));
	}
	for (i = 0; i < NPROCS; i++) {
		if (wait(&status) < 0 || !WIFEXITED(status) ||
		    WEXITSTATUS(status) != 0)
			failed = 1;
	}
	if (failed)
		printf("FAIL: a worker failed\n");
	else
		printf("PASS: %d processes forked for %d seconds\n", NPROCS, seconds);
	return failed;
}
