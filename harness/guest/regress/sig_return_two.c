/*
 * Check that two signals that a sigreturn(2) lets through get correct
 * signal frames.
 *
 * When a sigreturn(2) unblocks a pending caught signal, PM makes the frame
 * of that signal at once, before its reply (signals_itself() in PM). The
 * kernel puts the frame at the restored stack pointer, in the place of the
 * frame of the handler that returned. A second signal gets its frame below
 * the first one, on the stack of sigreturn() in libc, where the message for
 * the reply of PM is. PM made this second frame before the reply too, thus
 * the reply changed the sigcontext of the second frame (on amd64: the trap
 * style and the magic number). At the end of that handler, the kernel printed
 * "kernel sigreturn: corrupt signal context" and then panicked with
 * "unknown trap style recorded".
 *
 * The handler of SIGUSR1 blocks SIGHUP and SIGUSR2 (sa_mask) and sends both
 * to its process. At its sigreturn(2), both become deliverable. Each handler
 * examines the magic number of its own sigcontext before it returns, and
 * stops the program with a FAIL line if it is not correct.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ROUNDS		200
#define TIME_LIMIT	30

static volatile sig_atomic_t got_hup, got_usr2;

static void
check_context(int sig, void *ctx)
{
	struct sigcontext *scp = ctx;
	char buf[128];

	if (scp->sc_magic != SC_MAGIC) {
		snprintf(buf, sizeof(buf), "FAIL: the sigcontext of signal %d "
		    "has the magic number 0x%x, not 0x%x\n", sig,
		    (unsigned)scp->sc_magic, (unsigned)SC_MAGIC);
		write(STDOUT_FILENO, buf, strlen(buf));
		_exit(1);		/* the sigreturn(2) would fail */
	}
}

static void
on_usr1(int sig, siginfo_t *si, void *ctx)
{

	(void)si;
	kill(getpid(), SIGHUP);
	kill(getpid(), SIGUSR2);
	check_context(sig, ctx);
}

static void
on_other(int sig, siginfo_t *si, void *ctx)
{

	(void)si;
	if (sig == SIGHUP)
		got_hup++;
	else
		got_usr2++;
	check_context(sig, ctx);
}

int
main(void)
{
	struct sigaction sa;
	int i;

	alarm(TIME_LIMIT);

	memset(&sa, 0, sizeof(sa));
	sa.sa_flags = SA_SIGINFO;
	sa.sa_sigaction = on_other;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGHUP, &sa, NULL) != 0 ||
	    sigaction(SIGUSR2, &sa, NULL) != 0) {
		perror("sigaction");
		return 2;
	}
	sa.sa_sigaction = on_usr1;
	sigaddset(&sa.sa_mask, SIGHUP);
	sigaddset(&sa.sa_mask, SIGUSR2);
	if (sigaction(SIGUSR1, &sa, NULL) != 0) {
		perror("sigaction");
		return 2;
	}

	for (i = 0; i < ROUNDS; i++) {
		kill(getpid(), SIGUSR1);
		if (got_hup != i + 1 || got_usr2 != i + 1) {
			printf("FAIL: round %d: %d SIGHUP and %d SIGUSR2, not "
			    "%d of each\n", i, (int)got_hup, (int)got_usr2,
			    i + 1);
			return 1;
		}
	}
	printf("ok: %d rounds; each handler had a correct sigcontext\n",
	    ROUNDS);
	return 0;
}
