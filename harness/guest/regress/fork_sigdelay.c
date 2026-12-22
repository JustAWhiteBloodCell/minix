/*
 * Check that the child of a process that gets signals during fork(2) can catch
 * signals.
 *
 * A sender sends SIGUSR1 to a process again and again while the process calls
 * fork(2) for RUN_S seconds. Other processes call getpid(2), thus the message of
 * the fork(2) waits in the queue of PM. Each child sends SIGUSR1 to itself, and
 * its handler must run before kill(2) returns.
 *
 * Root cause of the failure: PM cannot stop a process that is busy with a call
 * to PM. PM then keeps DELAY_CALL for the process until the kernel sends
 * SIGSNDELAY. When the call was a fork(2), PM gave DELAY_CALL to the child too,
 * but the kernel sends no SIGSNDELAY for the child: the child never caught a
 * signal.
 *
 * The program must be static. In a dynamic program, rtld blocks the signals
 * during a fork(2).
 */
#include <sys/wait.h>
#include <err.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define NHELPERS	6	/* the first one is the sender */
#define RUN_S		10
#define LIMIT_S		60
#define PAUSE_US	500	/* between two signals: the forks must continue */

static volatile sig_atomic_t caught;
static pid_t helpers[NHELPERS];

static void
handler(int sig)
{

	caught = 1;
}

static void
stop_helpers(void)
{
	int i;

	for (i = 0; i < NHELPERS; i++)
		if (helpers[i] > 0)
			(void)kill(helpers[i], SIGKILL);
}

int
main(void)
{
	struct sigaction sa = { .sa_handler = handler };
	pid_t target = getpid(), pid;
	time_t end;
	int i, status, forks, bad = 0;

	alarm(LIMIT_S);
	(void)sigemptyset(&sa.sa_mask);
	sa.sa_flags = SA_RESTART;
	if (sigaction(SIGUSR1, &sa, NULL) != 0)
		err(1, "sigaction");
	for (i = 0; i < NHELPERS; i++) {
		if ((helpers[i] = fork()) == -1)
			err(1, "fork");
		if (helpers[i] == 0) {
			alarm(LIMIT_S);
			if (i > 0)
				for (;;)
					(void)getpgid(0);
			while (kill(target, SIGUSR1) == 0)
				(void)usleep(PAUSE_US);
			_exit(0);
		}
	}
	end = time(NULL) + RUN_S;
	for (forks = 0; time(NULL) < end; forks++) {
		if ((pid = fork()) == -1) {
			printf("FAIL: fork: errno %d\n", errno);
			stop_helpers();
			return 1;
		}
		if (pid == 0) {
			caught = 0;
			(void)kill(getpid(), SIGUSR1);
			_exit(caught ? 0 : 1);
		}
		while (waitpid(pid, &status, 0) == -1)
			if (errno != EINTR)
				err(1, "waitpid");
		if (status != 0)
			bad++;
	}
	stop_helpers();
	if (bad != 0) {
		printf("FAIL: %d of %d children did not catch a signal\n", bad,
		    forks);
		return 1;
	}
	printf("ok: %d children caught a signal\n", forks);
	return 0;
}
