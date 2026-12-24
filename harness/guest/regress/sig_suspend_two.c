/*
 * sigsuspend(2) lets two pending signals through, and each handler makes a
 * call to PM at once.
 *
 * The process blocks SIGUSR1 and SIGUSR2, sends both to itself, and calls
 * sigsuspend(2) with an empty mask. The PM thread that does the sigsuspend(2)
 * makes the frame of the first signal, replies EINTR and resumes the process.
 * Then it does the second signal: it stops the process and asks VFS to
 * interrupt a call. The process can run on a different CPU between these two
 * steps, and the handler of the first signal then calls sigprocmask(2), which
 * a different PM thread receives. The program does this ROUNDS times, and
 * checks that each round runs the two handlers.
 *
 * Root cause of the failure: after its reply, the PM thread still took the
 * process as its caller, and stopped it without a delay (stop_proc() with
 * may_delay FALSE). The kernel stopped the process although it waited for the
 * reply of its new call. The thread of the new call then found a stopped
 * process with a VFS call, and PM ended with the assertion in
 * do_sigprocmask(). The node then does not answer: the harness reports that
 * the check did not end.
 */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ROUNDS		5000
#define TIME_LIMIT	50	/* seconds */

static volatile sig_atomic_t caught;

static void
handler(int sig)
{
	sigset_t set;

	sigfillset(&set);
	sigprocmask(SIG_SETMASK, &set, NULL);
	caught |= sig == SIGUSR1 ? 1 : 2;
}

int
main(void)
{
	struct sigaction sa;
	sigset_t block, empty;
	int i, failures = 0;

	alarm(TIME_LIMIT);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handler;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = SA_NODEFER;
	if (sigaction(SIGUSR1, &sa, NULL) != 0 ||
	    sigaction(SIGUSR2, &sa, NULL) != 0) {
		perror("sigaction");
		return 1;
	}
	sigemptyset(&block);
	sigaddset(&block, SIGUSR1);
	sigaddset(&block, SIGUSR2);
	sigemptyset(&empty);
	sigprocmask(SIG_BLOCK, &block, NULL);

	for (i = 0; i < ROUNDS; i++) {
		caught = 0;
		kill(getpid(), SIGUSR1);
		kill(getpid(), SIGUSR2);
		while (caught != 3)
			sigsuspend(&empty);
		sigprocmask(SIG_SETMASK, &block, NULL);
	}
	if (caught != 3) {
		printf("FAIL: the handlers ran for signals %d\n", (int)caught);
		failures++;
	}
	printf("%s: %d rounds of two signals through sigsuspend(2)\n",
	    failures ? "FAIL" : "ok", i);
	return failures != 0;
}
