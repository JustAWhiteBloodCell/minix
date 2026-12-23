/*
 * explicit_bzero(3) must write its zeroes also when the program does not
 * read the memory again. The compiler removes such a memset(3).
 *
 * Root cause of the check: libc did not have the function, thus software
 * that wipes keys with it (pkg, curl) did not build, or used a memset(3)
 * that the compiler can remove.
 *
 * A signal handler runs on a stack of its own, puts a pattern in a local
 * buffer and wipes it. Then main() looks for the pattern in that stack.
 */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PATTERN	0xa7
#define KEYLEN	64

static void (*volatile use)(unsigned char *);
static volatile sig_atomic_t ran;

/* The compiler cannot see through "use", thus the buffer is in memory. */
static void
fill(unsigned char *key)
{
	int i;

	for (i = 0; i < KEYLEN; i++)
		key[i] = PATTERN;
}

static void
handler(int sig)
{
	unsigned char key[KEYLEN];

	(void)sig;
	use(key);
	explicit_bzero(key, sizeof(key));
	ran = 1;
}

int
main(void)
{
	unsigned char edge[5] = { 1, 2, 3, 4, 5 };
	struct sigaction sa;
	unsigned char *stack;
	stack_t ss;
	size_t i, left = 0;

	alarm(30);

	explicit_bzero(edge + 1, 3);
	explicit_bzero(edge, 0);
	if (edge[0] != 1 || edge[1] || edge[2] || edge[3] || edge[4] != 5) {
		printf("FAIL: wrong bytes: %d %d %d %d %d\n", edge[0], edge[1],
		    edge[2], edge[3], edge[4]);
		return 1;
	}

	if ((stack = calloc(1, SIGSTKSZ)) == NULL)
		return 1;
	memset(&ss, 0, sizeof(ss));
	ss.ss_sp = stack;
	ss.ss_size = SIGSTKSZ;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handler;
	sa.sa_flags = SA_ONSTACK;
	use = fill;
	if (sigaltstack(&ss, NULL) != 0 ||
	    sigaction(SIGUSR1, &sa, NULL) != 0 || raise(SIGUSR1) != 0 ||
	    !ran) {
		printf("FAIL: the handler did not run\n");
		return 1;
	}

	for (i = 0; i < SIGSTKSZ; i++)
		if (stack[i] == PATTERN)
			left++;
	if (left >= KEYLEN / 2) {
		printf("FAIL: %zu bytes of the key are in memory\n", left);
		return 1;
	}
	printf("explicit_bzero: OK\n");
	return 0;
}
