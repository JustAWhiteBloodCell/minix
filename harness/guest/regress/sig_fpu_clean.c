/*
 * sig_fpu_clean: a signal handler starts with a clean FPU state, and the code
 * that the signal interrupted keeps its FPU state.
 *
 * The program writes a pattern into xmm7 and sends a signal to itself. The
 * handler reads xmm7 before anything else uses it: it must be 0, the value of
 * the clean state. After the handler, xmm7 must have the pattern again (the
 * kernel loads it from the signal context at sigreturn(2)).
 *
 * Root cause of the failure: do_sigsend() saved the FPU state of the process
 * for the frame and cleared MF_FPU_INITIALIZED for a clean handler state, but
 * the CPU of the process kept the FPU (save_fpu() keeps the registers). The
 * handler thus ran with the old registers, not with a clean state, and the
 * kernel took the registers as unused. When a different process later used
 * the FPU of that CPU, the kernel saved the registers of the process, and the
 * next restore_fpu() loaded the clean state in their place because
 * MF_FPU_INITIALIZED was clear. In posix test79, a preemption in libc
 * sigreturn() between the load of the saved signal mask into xmm0 and its
 * store into the message made the mask empty: the reply signal then came
 * before sigsuspend(2), and the test waited forever.
 */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ROUNDS		2000
#define PATTERN		0x5a5a1234u

static volatile unsigned handler_xmm7[4];

static void
handler(int sig)
{
	unsigned v[4];

	(void)sig;
	__asm__ volatile("movdqu %%xmm7, %0" : "=m"(v) :: "memory");
	memcpy((void *)handler_xmm7, v, sizeof(v));
}

int
main(void)
{
	struct sigaction sa;
	unsigned v[4];
	int i, dirty = 0, lost = 0;

	alarm(60);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handler;
	if (sigaction(SIGUSR1, &sa, NULL) != 0) {
		printf("FAIL: sigaction\n");
		return 1;
	}

	for (i = 0; i < ROUNDS; i++) {
		__asm__ volatile("movd %0, %%xmm7\n\tpshufd $0, %%xmm7, %%xmm7"
		    :: "r"(PATTERN + i) : "xmm7");
		kill(getpid(), SIGUSR1);
		__asm__ volatile("movdqu %%xmm7, %0" : "=m"(v) :: "memory");
		if (handler_xmm7[0] != 0 || handler_xmm7[3] != 0) {
			if (dirty++ == 0)
				printf("FAIL: round %d: the handler has xmm7 "
				    "0x%x, not the clean value 0\n", i,
				    handler_xmm7[0]);
		}
		if (v[0] != PATTERN + i || v[3] != PATTERN + i) {
			if (lost++ == 0)
				printf("FAIL: round %d: after the handler "
				    "xmm7 is 0x%x, not 0x%x\n", i, v[0],
				    PATTERN + i);
		}
	}
	if (dirty || lost) {
		printf("FAIL: %d of %d handlers had an old FPU state, %d rounds "
		    "lost the FPU state\n", dirty, ROUNDS, lost);
		return 1;
	}
	printf("ok: %d handlers had a clean FPU state\n", ROUNDS);
	return 0;
}
