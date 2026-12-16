/*
 * Keep PM busy for the given number of seconds. Child processes send signals
 * to each other without a stop. Each signal makes PM stop the target process
 * and change its context, also when the target runs on another CPU.
 */
#include <sys/wait.h>

#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

#define CHILDREN	3

static void
catch(int sig)
{
	(void)sig;
}

int
main(int argc, char **argv)
{
	pid_t pids[CHILDREN];
	int i;

	signal(SIGUSR1, catch);
	for (i = 0; i < CHILDREN; i++) {
		if ((pids[i] = fork()) == 0) {
			/* Send signals to the child before this one. */
			pid_t to = i > 0 ? pids[i - 1] : getpid();
			for (;;)
				kill(to, SIGUSR1);
		}
	}
	sleep(argc > 1 ? atoi(argv[1]) : 6);
	for (i = 0; i < CHILDREN; i++) {
		kill(pids[i], SIGKILL);
		waitpid(pids[i], NULL, 0);
	}
	return 0;
}
