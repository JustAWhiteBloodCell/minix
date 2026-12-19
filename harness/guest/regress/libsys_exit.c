/*
 * Check that a program that links with libsys, but is not a system
 * service, exits with its status.
 *
 * Root cause: libsys gives _exit() as sef_exit(), the exit of a system
 * service: it uses the kernel call sys_exit(). An ordinary process cannot
 * make the kernel call, thus sef_exit() wrote a warning and stopped in an
 * endless loop. Programs of the driver shims (libfbsdkpi, liblinuxkpi)
 * link with libsys and also run as ordinary processes for their checks.
 *
 * The check starts a child that calls exit(3) and waits for it with a
 * time limit. Link it statically with -lsys.
 */
#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void
on_alarm(int sig)
{

	(void)sig;
}

int
main(void)
{
	pid_t pid;
	int status;

	pid = fork();
	if (pid == -1) {
		printf("FAIL: fork: errno %d\n", errno);
		return 1;
	}
	if (pid == 0)
		exit(3);
	signal(SIGALRM, on_alarm);
	alarm(10);
	if (waitpid(pid, &status, 0) != pid) {
		printf("FAIL: the child did not exit in 10 seconds\n");
		kill(pid, SIGKILL);
		waitpid(pid, &status, 0);
		return 1;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 3) {
		printf("FAIL: exit status %#x, not exit(3)\n", status);
		return 1;
	}
	return 0;
}
