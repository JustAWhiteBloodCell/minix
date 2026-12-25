/*
 * fpu_state: the FPU state of a process, with the AVX registers.
 *
 * 1. A process that starts with exec(2) gets a clean FPU state: the SSE
 *    registers are 0 and MXCSR has its default value 0x1f80. The kernel
 *    gave a new process the registers of the process that used the FPU
 *    last on the CPU, with only FNINIT, which does not touch the SSE
 *    registers or MXCSR. Thus a process could read the registers of
 *    another process.
 * 2. When the CPU has AVX, the kernel turns it on for processes:
 *    CPUID shows OSXSAVE, and XCR0 has the SSE and AVX bits. The kernel
 *    did not set CR4.OSXSAVE, so no program could use AVX (for example the
 *    AES-GCM code of OpenSSL ran at one fifth of its speed).
 * 3. More processes than CPUs use all 16 YMM registers and spin, so that
 *    the clock switches between them: each keeps its own values, because
 *    the kernel saves and loads the full 256 bits of each register.
 * 4. The same with a timer signal whose handler writes other values into
 *    all YMM registers and spins: after sigreturn(2) the interrupted code
 *    has its own YMM registers again. The signal context had only the
 *    FXSAVE part, and sigreturn(2) kept the upper halves of the YMM
 *    registers of the last saved state: the values of the handler when
 *    the clock switched to another process during the handler.
 *
 * The parent writes a pattern into xmm15 and a different MXCSR, then starts
 * itself again with exec(2) in a child. The child reads xmm15 and MXCSR
 * before anything else uses them.
 */
#include <sys/time.h>
#include <sys/wait.h>
#include <cpuid.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ROUNDS		20
#define ROUNDS_YMM	400
#define SPIN		2000000
#define WORKERS		4
#define MXCSR_DEFAULT	0x1f80
#define MXCSR_OTHER	0x9fc0	/* flush to zero, denormals are zero */

static int failures;

static int
child_check(void)
{
	uint64_t x[2];
	uint32_t mxcsr;

	__asm__ volatile ("movdqu %%xmm15, %0" : "=m" (x));
	__asm__ volatile ("stmxcsr %0" : "=m" (mxcsr));
	if (x[0] != 0 || x[1] != 0) {
		printf("FAIL: a new process has xmm15 = %016llx%016llx of "
		    "another process\n", (unsigned long long)x[1],
		    (unsigned long long)x[0]);
		return 1;
	}
	if (mxcsr != MXCSR_DEFAULT) {
		printf("FAIL: a new process has MXCSR %#x, expected %#x\n",
		    mxcsr, MXCSR_DEFAULT);
		return 1;
	}
	return 0;
}

static void
check_new_process(const char *self)
{
	uint64_t pat[2] = { 0x1122334455667788ULL, 0x99aabbccddeeff00ULL };
	uint32_t mxcsr = MXCSR_OTHER, old;
	int i, status, bad = 0;
	pid_t pid;

	for (i = 0; i < ROUNDS; i++) {
		__asm__ volatile ("stmxcsr %0" : "=m" (old));
		__asm__ volatile ("movdqu %0, %%xmm15" : : "m" (pat));
		__asm__ volatile ("ldmxcsr %0" : : "m" (mxcsr));
		pid = fork();
		if (pid == 0) {
			execl(self, self, "child", (char *)NULL);
			_exit(2);
		}
		__asm__ volatile ("ldmxcsr %0" : : "m" (old));
		if (pid < 0 || waitpid(pid, &status, 0) != pid ||
		    !WIFEXITED(status) || WEXITSTATUS(status) != 0)
			bad++;
	}
	if (bad != 0) {
		printf("FAIL: %d of %d new processes did not get a clean FPU "
		    "state\n", bad, ROUNDS);
		failures++;
	} else
		printf("%d new processes got a clean FPU state\n", ROUNDS);
}

static int
avx_on(void)
{
	unsigned int a, b, c, d;
	uint32_t lo, hi;

	__cpuid(1, a, b, c, d);
	if (!(c & bit_AVX)) {
		printf("the CPU has no AVX\n");
		return 0;
	}
	if (!(c & bit_OSXSAVE)) {
		printf("FAIL: the CPU has AVX, but CPUID shows no OSXSAVE\n");
		failures++;
		return 0;
	}
	__asm__ volatile ("xgetbv" : "=a" (lo), "=d" (hi) : "c" (0));
	if ((lo & 6) != 6) {
		printf("FAIL: XCR0 is %#x: SSE and AVX are not on\n", lo);
		failures++;
		return 0;
	}
	printf("AVX is on, XCR0 %#x\n", lo);
	return 1;
}

/*
 * Fill the 16 YMM registers from 'in', spin, and store them to 'out'.  The
 * spin is long enough that the clock switches to the other processes in
 * some of the rounds.
 */
static void
ymm_round(const uint64_t in[16][4], uint64_t out[16][4])
{
	__asm__ volatile (
	    "vmovdqu 0(%0), %%ymm0\n\t"    "vmovdqu 32(%0), %%ymm1\n\t"
	    "vmovdqu 64(%0), %%ymm2\n\t"   "vmovdqu 96(%0), %%ymm3\n\t"
	    "vmovdqu 128(%0), %%ymm4\n\t"  "vmovdqu 160(%0), %%ymm5\n\t"
	    "vmovdqu 192(%0), %%ymm6\n\t"  "vmovdqu 224(%0), %%ymm7\n\t"
	    "vmovdqu 256(%0), %%ymm8\n\t"  "vmovdqu 288(%0), %%ymm9\n\t"
	    "vmovdqu 320(%0), %%ymm10\n\t" "vmovdqu 352(%0), %%ymm11\n\t"
	    "vmovdqu 384(%0), %%ymm12\n\t" "vmovdqu 416(%0), %%ymm13\n\t"
	    "vmovdqu 448(%0), %%ymm14\n\t" "vmovdqu 480(%0), %%ymm15\n\t"
	    "movl %2, %%eax\n\t"
	    "1: decl %%eax\n\t"
	    "jnz 1b\n\t"
	    "vmovdqu %%ymm0, 0(%1)\n\t"    "vmovdqu %%ymm1, 32(%1)\n\t"
	    "vmovdqu %%ymm2, 64(%1)\n\t"   "vmovdqu %%ymm3, 96(%1)\n\t"
	    "vmovdqu %%ymm4, 128(%1)\n\t"  "vmovdqu %%ymm5, 160(%1)\n\t"
	    "vmovdqu %%ymm6, 192(%1)\n\t"  "vmovdqu %%ymm7, 224(%1)\n\t"
	    "vmovdqu %%ymm8, 256(%1)\n\t"  "vmovdqu %%ymm9, 288(%1)\n\t"
	    "vmovdqu %%ymm10, 320(%1)\n\t" "vmovdqu %%ymm11, 352(%1)\n\t"
	    "vmovdqu %%ymm12, 384(%1)\n\t" "vmovdqu %%ymm13, 416(%1)\n\t"
	    "vmovdqu %%ymm14, 448(%1)\n\t" "vmovdqu %%ymm15, 480(%1)\n\t"
	    "vzeroupper\n\t"
	    : : "r" (in), "r" (out), "i" (SPIN)
	    : "rax", "memory", "cc",
	      "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
	      "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14",
	      "xmm15");
}

/* Write other values into all YMM registers, and spin. */
static void
ymm_handler(int sig)
{
	static uint64_t junk[4] __attribute__((aligned(32))) =
	    { 0xdeadbeefdeadbeefULL, 0xfeedfacefeedfaceULL,
	      0x0badf00d0badf00dULL, 0xcafebabecafebabeULL };

	(void)sig;
	__asm__ volatile (
	    "vmovdqa (%0), %%ymm0\n\t"
	    "vmovdqa %%ymm0, %%ymm1\n\t"  "vmovdqa %%ymm0, %%ymm2\n\t"
	    "vmovdqa %%ymm0, %%ymm3\n\t"  "vmovdqa %%ymm0, %%ymm4\n\t"
	    "vmovdqa %%ymm0, %%ymm5\n\t"  "vmovdqa %%ymm0, %%ymm6\n\t"
	    "vmovdqa %%ymm0, %%ymm7\n\t"  "vmovdqa %%ymm0, %%ymm8\n\t"
	    "vmovdqa %%ymm0, %%ymm9\n\t"  "vmovdqa %%ymm0, %%ymm10\n\t"
	    "vmovdqa %%ymm0, %%ymm11\n\t" "vmovdqa %%ymm0, %%ymm12\n\t"
	    "vmovdqa %%ymm0, %%ymm13\n\t" "vmovdqa %%ymm0, %%ymm14\n\t"
	    "vmovdqa %%ymm0, %%ymm15\n\t"
	    "movl %1, %%eax\n\t"
	    "1: decl %%eax\n\t"
	    "jnz 1b\n\t"
	    : : "r" (junk), "i" (SPIN) : "rax", "memory", "cc",
	      "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
	      "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14",
	      "xmm15");
}

/* Return the number of rounds in which a YMM register changed. */
static int
ymm_worker(uint64_t seed)
{
	static uint64_t in[16][4] __attribute__((aligned(32)));
	static uint64_t out[16][4] __attribute__((aligned(32)));
	int i, j, round, bad = 0;

	for (round = 0; round < ROUNDS_YMM; round++) {
		for (i = 0; i < 16; i++)
			for (j = 0; j < 4; j++)
				in[i][j] = seed ^ ((uint64_t)round << 32) ^
				    (i * 4 + j) * 0x0101010101010101ULL;
		ymm_round((const uint64_t (*)[4])in, out);
		if (memcmp(in, out, sizeof(in)) != 0)
			bad++;
	}
	return bad;
}

static void
check_ymm_switch(int with_signals)
{
	pid_t pid[WORKERS];
	int i, status, bad = 0;

	for (i = 0; i < WORKERS; i++) {
		pid[i] = fork();
		if (pid[i] == 0) {
			alarm(120);
			if (with_signals) {
				struct itimerval it;

				signal(SIGPROF, ymm_handler);
				it.it_interval.tv_sec = 0;
				it.it_interval.tv_usec = 3000;
				it.it_value = it.it_interval;
				setitimer(ITIMER_PROF, &it, NULL);
			}
			_exit(ymm_worker(0x5a5a5a5a5a5a5a5aULL *
			    (uint64_t)(i + 1)) != 0);
		}
	}
	for (i = 0; i < WORKERS; i++)
		if (pid[i] < 0 || waitpid(pid[i], &status, 0) != pid[i] ||
		    !WIFEXITED(status) || WEXITSTATUS(status) != 0)
			bad++;
	if (bad != 0) {
		printf("FAIL: %d of %d processes lost the value of a YMM "
		    "register over a context switch%s\n", bad, WORKERS,
		    with_signals ? " with signals" : "");
		failures++;
	} else
		printf("%d processes kept their YMM registers in %d rounds%s\n",
		    WORKERS, ROUNDS_YMM, with_signals ? " with signals" : "");
}

int
main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "child") == 0)
		return child_check();

	alarm(300);
	check_new_process(argv[0][0] == '/' ? argv[0] : "./fpu_state");
	if (avx_on()) {
		check_ymm_switch(0);
		check_ymm_switch(1);
	}

	return failures != 0;
}
