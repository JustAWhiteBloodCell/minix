/*
 * c11_headers: the C11 headers <stdalign.h> and <stdnoreturn.h>, and
 * static_assert of <assert.h>.
 *
 * Root causes: the base system installed only stdatomic.h and tgmath.h of
 * the clang headers in /usr/include/clang-13.0; <stdalign.h> and
 * <stdnoreturn.h> were missing. <assert.h> did not define the C11 macro
 * static_assert. Thus Mesa (util/macros.h, compiler/shader_enums.h) did
 * not compile. The check compiles with the headers in C11 mode and uses
 * alignas, alignof, noreturn and static_assert.
 */
#include <assert.h>
#include <stdalign.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdnoreturn.h>

static alignas(64) char block[8];

static_assert(sizeof(int) >= 2, "int has 16 bits at least");

static noreturn void
stop(int status)
{
	exit(status);
}

int
main(void)
{
	if (alignof(max_align_t) < alignof(double) ||
	    ((unsigned long)block % 64) != 0) {
		printf("FAIL: alignas/alignof\n");
		stop(1);
	}
	printf("c11_headers: all checks pass\n");
	stop(0);
}
