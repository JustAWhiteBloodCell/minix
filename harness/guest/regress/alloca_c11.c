/*
 * alloca_c11: alloca() in strict C11 mode (-std=c11) is the alloca of the
 * compiler (__builtin_alloca), not a call of the alloca function of libc.
 *
 * Root cause: <stdlib.h> declared alloca() as a function for clang and
 * gcc. In the GNU modes clang knows the name as a built-in, but with
 * -std=c11 it calls the libc function. That function moves the stack
 * pointer, and the compiler does not know it: the epilogue of the caller
 * then restores the saved registers and the return address from the wrong
 * place. Mesa (iris_bo_wait_syncobj(), with -std=c11) returned to the value
 * of a syncobj handle, and the X server got SIGSEGV at address 0x3 when
 * glamor started on iris.
 *
 * The check calls a function that fills an alloca() buffer and that keeps
 * values in callee-saved registers, many times, and checks the results.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(alloca)
#error "alloca is not a macro for __builtin_alloca"
#endif

static int failures;

__attribute__((noinline)) static unsigned
fill(unsigned n, unsigned seed)
{
	volatile unsigned *buf = alloca(n * sizeof(*buf));
	unsigned i, sum = 0;

	for (i = 0; i < n; i++)
		buf[i] = seed + i;
	for (i = 0; i < n; i++)
		sum += buf[i];
	return sum;
}

int
main(void)
{
	unsigned n, expect;
	int round;

	for (round = 0; round < 1000; round++) {
		n = 1 + round % 64;
		expect = n * 3u + n * (n - 1) / 2;
		if (fill(n, 3) != expect) {
			printf("FAIL: the sum of an alloca buffer of %u words\n", n);
			failures++;
			break;
		}
	}
	if (failures == 0)
		printf("alloca_c11: all checks pass\n");
	return failures != 0;
}
