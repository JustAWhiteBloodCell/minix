/*
 * reallocarray() is in the default name space of <stdlib.h>, as in
 * POSIX.1-2024 and NetBSD.
 *
 * Root cause: <stdlib.h> declared reallocarray() only with
 * _OPENBSD_SOURCE. libc has the function, thus a configure or meson check
 * that links a test program finds it, but a program that includes
 * <stdlib.h> without _OPENBSD_SOURCE gets no declaration. The X server
 * 26.1 then does not compile (implicit declaration, an error with
 * -Werror=implicit-function-declaration).
 *
 * Second root cause: on an overflow of nmemb * size, reallocarray() gave
 * the EOVERFLOW of reallocarr(). POSIX.1-2024 and OpenBSD specify ENOMEM.
 *
 * The check compiles with -Werror=implicit-function-declaration and no
 * feature macros. It also checks the overflow test of the function.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int
main(void)
{
	int *p, *q;
	int failures = 0;

	if ((p = reallocarray(NULL, 4, sizeof(*p))) == NULL) {
		printf("FAIL: reallocarray of 4 elements gives NULL\n");
		return 1;
	}
	p[3] = 7;
	if ((q = reallocarray(p, 1000, sizeof(*p))) == NULL || q[3] != 7) {
		printf("FAIL: reallocarray to 1000 elements lost the data\n");
		failures++;
	} else
		p = q;
	errno = 0;
	if (reallocarray(p, SIZE_MAX / 2, 4) != NULL || errno != ENOMEM) {
		printf("FAIL: reallocarray with an overflow of the size does not "
		    "give NULL and ENOMEM (errno %d)\n", errno);
		failures++;
	}
	free(p);
	return failures != 0;
}
