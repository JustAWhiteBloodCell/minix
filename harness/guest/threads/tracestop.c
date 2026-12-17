/*
 * A process that ptrace(2) stops must stop on all CPUs.
 *
 * The child counts in a loop and makes no system calls. The parent traces
 * the child, stops it with a signal, and waits until waitpid(2) reports the
 * stop. Then the parent reads the counter of the child two times, 100 ms
 * apart, with PT_READ_D. If the value changes, the child still runs on its
 * CPU: then PM can also free the child and its page table while the CPU
 * uses them. With one CPU, the check passes always.
 */
#include <sys/types.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define ROUNDS	20

static volatile long counter;

static long
peek(pid_t pid)
{
	long v;

	errno = 0;
	v = ptrace(T_GETDATA, pid, (void *)&counter, 0);
	if (v == -1 && errno != 0) {
		perror("ptrace T_GETDATA");
		exit(2);
	}
	return v;
}

int
main(void)
{
	pid_t pid;
	int i, status, moved = 0;
	long a, b;

	if ((pid = fork()) == -1) {
		perror("fork");
		return 2;
	}
	if (pid == 0) {
		if (ptrace(T_OK, 0, NULL, 0) == -1)
			_exit(2);
		for (;;)
			counter++;
	}

	for (i = 0; i < ROUNDS; i++) {
		usleep(20000);		/* let the child run */
		if (kill(pid, SIGUSR1) == -1 ||
		    waitpid(pid, &status, 0) != pid || !WIFSTOPPED(status)) {
			printf("FAIL: the child did not stop\n");
			kill(pid, SIGKILL);
			return 1;
		}
		a = peek(pid);
		usleep(100000);
		b = peek(pid);
		if (a != b)
			moved++;
		if (ptrace(T_RESUME, pid, (void *)1, 0) == -1) {
			perror("ptrace T_RESUME");
			return 2;
		}
	}
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);

	printf("%d of %d rounds: the stopped child ran\n", moved, ROUNDS);
	printf("%s\n", moved == 0 ? "PASS" : "FAIL");
	return moved != 0;
}
