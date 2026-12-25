/*
 * avx: the AVX state in the signal frames of a FreeBSD program
 * (docs/freebsd-compat.md). It checks that:
 * - the ucontext of a handler has the extended FPU state
 *   (_MC_HASFPXSTATE, mc_xfpustate and mc_xfpustate_len), with the upper
 *   half of %ymm0 of the interrupted code;
 * - a handler that changes %ymm0 does not change it for the interrupted
 *   code.
 * A change of mc_xfpustate in the handler does not go to the interrupted
 * code: the kernel loads the YMM state that it saved when it sent the
 * signal (docs/freebsd-compat.md).
 * Without AVX (CPUID shows no OSXSAVE or XCR0 has no AVX), it only prints
 * that it skips the checks. The harness nodes have AVX with
 * --qemu-arg=-cpu --qemu-arg=host.
 *
 * Root cause that it shows if it fails: the kernel gives only the FXSAVE
 * part of the FPU state in the MINIX sigcontext, and the shim gave only
 * that part in the FreeBSD frame: a handler did not see the AVX state of
 * the interrupted code.
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/types.h>
#include <sys/ucontext.h>
#include <machine/cpufunc.h>

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int fail;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: ");					\
		printf(__VA_ARGS__);					\
		printf("\n");						\
		fail = 1;						\
	}								\
} while (0)

static uint64_t pattern[4] __attribute__((aligned(32))) = {
	0x1111111111111111ULL, 0x2222222222222222ULL,
	0x3333333333333333ULL, 0x4444444444444444ULL };
static uint64_t other[4] __attribute__((aligned(32))) = {
	0x5555555555555555ULL, 0x6666666666666666ULL,
	0x7777777777777777ULL, 0x8888888888888888ULL };
static uint64_t result[4] __attribute__((aligned(32)));

static volatile int seen, has_x, x_ok;

static void
handler(int sig, siginfo_t *si, void *ctx)
{
	ucontext_t *uc = ctx;
	const uint64_t *ymmh;

	(void) sig;
	(void) si;
	seen = 1;
	has_x = (uc->uc_mcontext.mc_flags & _MC_HASFPXSTATE) != 0 &&
	    uc->uc_mcontext.mc_xfpustate != 0 &&
	    uc->uc_mcontext.mc_xfpustate_len >= 64 + 32;
	if (has_x) {
		/* The XSAVE header (64 bytes), then the upper halves of
		 * %ymm0 to %ymm15.
		 */
		ymmh = (const uint64_t *) (uc->uc_mcontext.mc_xfpustate + 64);
		x_ok = ymmh[0] == pattern[2] && ymmh[1] == pattern[3];
	}
	/* Change %ymm0 in the handler. */
	__asm__ volatile("vmovdqa %0, %%ymm0" : : "m" (other) : "xmm0");
}

/* Load %ymm0, send SIGUSR1 to this process with the kill system call,
 * and store %ymm0 after the handler.
 */
static void
run(void)
{
	__asm__ volatile(
	    "vmovdqa %1, %%ymm0\n\t"
	    "movq $37, %%rax\n\t"	/* SYS_kill */
	    "movq %2, %%rdi\n\t"
	    "movq $30, %%rsi\n\t"	/* SIGUSR1 */
	    "syscall\n\t"
	    "vmovdqa %%ymm0, %0\n\t"
	    "vzeroupper"
	    : "=m" (result)
	    : "m" (pattern), "r" ((uint64_t) getpid())
	    : "rax", "rdi", "rsi", "rdx", "rcx", "r8", "r9", "r10", "r11",
	      "xmm0", "memory");
}

int
main(void)
{
	struct sigaction sa;
	u_int regs[4];
	uint64_t xcr0;

	do_cpuid(1, regs);
	if (!(regs[2] & (1U << 27))) {
		printf("avx: no OSXSAVE, checks skipped\n");
		return 0;
	}
	xcr0 = rxcr(0);
	if ((xcr0 & 6) != 6) {
		printf("avx: XCR0 %#jx has no AVX, checks skipped\n",
		    (uintmax_t) xcr0);
		return 0;
	}

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = handler;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGUSR1, &sa, NULL);

	/* The handler sees the state, and its change stays in it. */
	run();
	CHECK(seen, "no signal");
	CHECK(has_x, "no extended FPU state in the ucontext");
	CHECK(x_ok, "mc_xfpustate does not have the upper half of %%ymm0");
	CHECK(memcmp(result, pattern, sizeof(result)) == 0,
	    "the handler changed %%ymm0: %#jx %#jx %#jx %#jx",
	    (uintmax_t) result[0], (uintmax_t) result[1],
	    (uintmax_t) result[2], (uintmax_t) result[3]);

	if (!fail)
		printf("avx: all checks passed\n");
	return fail;
}
