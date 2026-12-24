/*
 * signal: signal handlers of a FreeBSD program (docs/freebsd-compat.md,
 * step 1). It checks:
 *
 *  - a handler with SA_SIGINFO gets the FreeBSD si_code SI_USER (0x10001)
 *    and the process ID of kill(2), and the signal is blocked in the
 *    handler;
 *  - a handler of SIGSEGV gets si_addr, and a change of mc_rip in the
 *    FreeBSD ucontext takes effect at the return: the program continues
 *    after the instruction that faulted;
 *  - the signal mask of the ucontext is restored at the return;
 *  - the handler returns into the signal trampoline that
 *    kern.proc.sigtramp gives, as on FreeBSD (unwinders use it).
 *
 * Root cause that it shows if it fails: the shim gives PM its own handler
 * and translates the MINIX siginfo and sigcontext to the FreeBSD siginfo
 * and ucontext and back (sys_signal.c of minix/compat/fbsdshim).
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/user.h>

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

static volatile int got, code, pid_ok, blocked;
static volatile int segv;
static void *volatile ret_addr;

static void
on_usr1(int sig, siginfo_t *si, void *ucp)
{
	sigset_t cur;

	(void) ucp;
	ret_addr = __builtin_return_address(0);
	got = sig;
	code = si->si_code;
	pid_ok = si->si_pid == getpid();
	sigprocmask(SIG_BLOCK, NULL, &cur);
	blocked = sigismember(&cur, SIGUSR1);
}

static void
on_segv(int sig, siginfo_t *si, void *ucp)
{
	ucontext_t *uc = ucp;

	(void) sig;
	segv = si->si_addr == NULL;
	/* Skip "movl (%rax), %eax", 2 bytes. */
	uc->uc_mcontext.mc_rip += 2;
}

static int
check_tramp(void)
{
	struct kinfo_sigtramp kst;
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_SIGTRAMP, getpid() };
	size_t len = sizeof(kst);

	if (sysctl(mib, 4, &kst, &len, NULL, 0) != 0) {
		printf("FAIL: sysctl kern.proc.sigtramp\n");
		return 1;
	}
	if ((char *) ret_addr <= (char *) kst.ksigtramp_start ||
	    (char *) ret_addr >= (char *) kst.ksigtramp_end) {
		printf("FAIL: handler returns to %p, trampoline %p-%p\n",
		    ret_addr, kst.ksigtramp_start, kst.ksigtramp_end);
		return 1;
	}
	return 0;
}

int
main(int argc, char **argv)
{
	struct sigaction sa;
	sigset_t cur;
	int fail = 0;

	(void) argc;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_usr1;
	sa.sa_flags = SA_SIGINFO;
	if (sigaction(SIGUSR1, &sa, NULL) != 0) {
		printf("FAIL: sigaction SIGUSR1\n");
		fail = 1;
	}
	kill(getpid(), SIGUSR1);
	if (got != SIGUSR1 || code != SI_USER || !pid_ok) {
		printf("FAIL: SIGUSR1: signal %d, si_code 0x%x, si_pid %s\n",
		    got, code, pid_ok ? "right" : "wrong");
		fail = 1;
	}
	if (!blocked) {
		printf("FAIL: SIGUSR1 not blocked in its handler\n");
		fail = 1;
	}
	if (check_tramp())
		fail = 1;
	sigprocmask(SIG_BLOCK, NULL, &cur);
	if (sigismember(&cur, SIGUSR1)) {
		printf("FAIL: SIGUSR1 still blocked after the handler\n");
		fail = 1;
	}

	sa.sa_sigaction = on_segv;
	if (sigaction(SIGSEGV, &sa, NULL) != 0) {
		printf("FAIL: sigaction SIGSEGV\n");
		fail = 1;
	}
	__asm__ volatile("xorl %%eax, %%eax; movl (%%rax), %%eax" ::: "rax",
	    "memory");
	if (!segv) {
		printf("FAIL: SIGSEGV: si_addr is not NULL\n");
		fail = 1;
	}
	printf("%s: %s\n", argv[0], fail ? "FAIL" : "PASS");
	return fail;
}
