/*
 * Check that the child of fork(2) gets the FPU state of its parent, and that
 * the parent keeps its FPU state.
 *
 * The FPU of a CPU can hold the state of a process that does not run. A fork
 * and a move to another CPU need this state in memory. A CPU saves the state
 * before it becomes idle, and marks it as saved (fpu_saved). The kernel then
 * reads the memory, and does not stop the CPU with an IPI. The mark must go
 * when the process runs again: else the child gets an old state.
 *
 * More processes than CPUs do this at the same time. Each process changes the
 * control words of the SSE unit (MXCSR) and of the x87 unit before each fork,
 * and compares them in the child and in the parent. The C library does not
 * change these words. The parent also sleeps for a short time in some of the
 * rounds: its CPU then becomes idle, and saves the state.
 *
 * Usage: fork_fpu [NPROC [ROUNDS]]
 */
#include <sys/wait.h>

#include <err.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define TIME_LIMIT	100	/* seconds */

#define MXCSR_DEFAULT	0x1f80	/* all exceptions masked */
#define MXCSR_RC	13	/* the shift of the rounding control */
#define MXCSR_FZ	0x8000	/* flush to zero */
#define CW_DEFAULT	0x037f	/* all exceptions masked, 64-bit precision */
#define CW_RC		10	/* the shift of the rounding control */

struct fpu_words {
	uint32_t mxcsr;
	uint16_t cw;
};

static struct fpu_words
words_of(unsigned n)
{
	struct fpu_words w;

	w.mxcsr = MXCSR_DEFAULT | ((n & 3) << MXCSR_RC) |
	    ((n & 4) ? MXCSR_FZ : 0);
	w.cw = CW_DEFAULT | (((n >> 3) & 3) << CW_RC);
	return w;
}

static void
set_words(struct fpu_words w)
{

	__asm volatile("ldmxcsr %0; fldcw %1" : : "m" (w.mxcsr), "m" (w.cw));
}

/* Return 0 if the FPU has the words of n, or 1. */
static int
check_words(unsigned n, const char *who)
{
	struct fpu_words want = words_of(n), have;

	__asm volatile("stmxcsr %0; fnstcw %1" : "=m" (have.mxcsr),
	    "=m" (have.cw));
	if (have.mxcsr == want.mxcsr && have.cw == want.cw)
		return 0;
	printf("FAIL: round %u: the %s has mxcsr %#x and cw %#x, not %#x "
	    "and %#x\n", n, who, have.mxcsr, have.cw, want.mxcsr, want.cw);
	fflush(stdout);
	return 1;
}

static int
fork_rounds(unsigned rounds)
{
	unsigned n;
	int status;
	pid_t pid;

	for (n = 0; n < rounds; n++) {
		set_words(words_of(n));
		if (n % 16 == 0)
			usleep(1000);
		if ((pid = fork()) == -1)
			err(1, "fork");
		if (pid == 0)
			_exit(check_words(n, "child"));
		if (check_words(n, "parent"))
			return 1;
		if (waitpid(pid, &status, 0) != pid)
			err(1, "waitpid");
		if (status != 0 || check_words(n, "parent after the wait"))
			return 1;
	}
	return 0;
}

int
main(int argc, char **argv)
{
	int nproc = argc > 1 ? atoi(argv[1]) :
	    2 * (int)sysconf(_SC_NPROCESSORS_ONLN);
	unsigned rounds = argc > 2 ? (unsigned)atoi(argv[2]) : 1000;
	int i, status, failures = 0;

	alarm(TIME_LIMIT);
	for (i = 0; i < nproc; i++) {
		switch (fork()) {
		case -1:
			err(1, "fork");
		case 0:
			alarm(TIME_LIMIT);
			_exit(fork_rounds(rounds));
		}
	}
	while (wait(&status) != -1)
		failures += status != 0;
	if (failures) {
		printf("FAIL: %d of %d processes\n", failures, nproc);
		return 1;
	}
	printf("ok: %d processes, %u forks each\n", nproc, rounds);
	return 0;
}
