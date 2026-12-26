/*
 * avx: the AVX state in the signal frames of a FreeBSD program
 * (docs/freebsd-compat.md). It checks that:
 * - the ucontext of a handler has the extended FPU state
 *   (_MC_HASFPXSTATE, mc_xfpustate and mc_xfpustate_len), with the upper
 *   half of %ymm0 of the interrupted code;
 * - a handler that changes %ymm0 does not change it for the interrupted
 *   code;
 * - a change of the upper half of %ymm0 in mc_xfpustate goes to the
 *   interrupted code, as on FreeBSD.
 * Each check runs ROUNDS times: the first root cause below showed only in
 * some signals.
 * Without AVX (CPUID shows no OSXSAVE or XCR0 has no AVX), it only prints
 * that it skips the checks. The harness nodes have AVX with
 * --qemu-arg=-cpu --qemu-arg=host.
 *
 * Root causes that it shows if it fails:
 * - The shim took the AVX state with XSAVE when the handler started. The
 *   handler starts with a clean FPU: when the kernel had loaded it, XSAVE
 *   gave zeros and not the state of the interrupted code. The kernel gives
 *   the AVX state on the stack (struct fpu_ext): the shim must use it.
 * - The shim did not copy mc_xfpustate back at sigreturn.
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

#define ROUNDS	200

static volatile int seen, has_x, x_ok, set_x;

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
		if (set_x) {
			/* Change the interrupted code. */
			((uint64_t *) ymmh)[0] = other[2];
			((uint64_t *) ymmh)[1] = other[3];
		}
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
	uint64_t xcr0, want[4];
	int i, nseen = 0, nx = 0, nxok = 0, nsame = 0, nset = 0;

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
	for (i = 0; i < ROUNDS; i++) {
		seen = has_x = x_ok = 0;
		memset(result, 0, sizeof(result));
		run();
		nseen += seen;
		nx += has_x;
		nxok += x_ok;
		nsame += memcmp(result, pattern, sizeof(result)) == 0;
	}
	CHECK(nseen == ROUNDS, "no signal in %d of %d rounds",
	    ROUNDS - nseen, ROUNDS);
	CHECK(nx == ROUNDS, "no extended FPU state in the ucontext in %d of "
	    "%d rounds", ROUNDS - nx, ROUNDS);
	CHECK(nxok == ROUNDS, "mc_xfpustate does not have the upper half of "
	    "%%ymm0 in %d of %d rounds", ROUNDS - nxok, ROUNDS);
	CHECK(nsame == ROUNDS, "the handler changed %%ymm0 in %d of %d rounds",
	    ROUNDS - nsame, ROUNDS);

	/* A change of mc_xfpustate goes to the interrupted code. */
	want[0] = pattern[0];
	want[1] = pattern[1];
	want[2] = other[2];
	want[3] = other[3];
	set_x = 1;
	for (i = 0; i < ROUNDS; i++) {
		memset(result, 0, sizeof(result));
		run();
		nset += memcmp(result, want, sizeof(result)) == 0;
	}
	CHECK(nset == ROUNDS, "a change of mc_xfpustate did not go to the "
	    "interrupted code in %d of %d rounds (last %%ymm0: %#jx %#jx %#jx "
	    "%#jx)", ROUNDS - nset, ROUNDS, (uintmax_t) result[0],
	    (uintmax_t) result[1], (uintmax_t) result[2],
	    (uintmax_t) result[3]);

	if (!fail)
		printf("avx: all checks passed\n");
	return fail;
}
