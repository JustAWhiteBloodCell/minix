/*
 * Check that a program can find the stack of its main thread: the aux vector
 * has AT_STACKBASE, RLIMIT_STACK gives the size of the stack, and a local
 * variable of main() is in that range. libpthread uses these values for the
 * main thread. If RLIMIT_STACK is RLIM_INFINITY, the stack size of new
 * threads becomes 0 and libpthread stops at start-up.
 */
#include <sys/types.h>
#include <sys/exec_elf.h>
#include <sys/resource.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

const void *_dlauxinfo(void);

int
main(void)
{
	const AuxInfo *aux;
	struct rlimit rl;
	uintptr_t base = 0, here = (uintptr_t)&rl;
	int fail = 0;

	for (aux = _dlauxinfo(); aux->a_type != AT_NULL; aux++)
		if (aux->a_type == AT_STACKBASE)
			base = (uintptr_t)aux->a_v;
	if (base == 0) {
		printf("FAIL  the aux vector has AT_STACKBASE\n");
		fail = 1;
	} else
		printf("PASS  the aux vector has AT_STACKBASE\n");

	if (getrlimit(RLIMIT_STACK, &rl) != 0 || rl.rlim_cur == RLIM_INFINITY ||
	    rl.rlim_cur > SIZE_MAX || rl.rlim_cur == 0) {
		printf("FAIL  RLIMIT_STACK gives a finite stack size\n");
		fail = 1;
	} else
		printf("PASS  RLIMIT_STACK gives a finite stack size\n");

	if (fail == 0 && (here >= base || here < base - (uintptr_t)rl.rlim_cur)) {
		printf("FAIL  the stack of main() is in the range "
		    "(%#lx, base %#lx, size %#llx)\n", (unsigned long)here,
		    (unsigned long)base, (unsigned long long)rl.rlim_cur);
		fail = 1;
	} else if (fail == 0)
		printf("PASS  the stack of main() is in the range\n");

	return fail;
}
