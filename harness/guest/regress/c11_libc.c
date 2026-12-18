/*
 * The C11 functions aligned_alloc(3) and timespec_get(3) are in libc, and
 * <stddef.h> has the C11 type max_align_t. libc++ uses them for operator
 * new with an alignment, for std::timespec_get and for std::max_align_t.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fail;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s\n", what);
		fail = 1;
	}
}

int
main(void)
{
	struct timespec ts;
	size_t align;
	void *p;
	time_t now;

	check(_Alignof(max_align_t) >= _Alignof(long double) &&
	    _Alignof(max_align_t) >= _Alignof(long long),
	    "max_align_t has the largest alignment of the scalar types");
	p = malloc(1);
	check(p != NULL &&
	    ((uintptr_t)p & (_Alignof(max_align_t) - 1)) == 0,
	    "malloc gives memory with the alignment of max_align_t");
	free(p);

	for (align = 1; align <= 4096; align <<= 1) {
		p = aligned_alloc(align, 3 * align);
		check(p != NULL, "aligned_alloc gives memory");
		if (p == NULL)
			continue;
		check(((uintptr_t)p & (align - 1)) == 0,
		    "aligned_alloc gives memory with the alignment");
		memset(p, 0x5a, 3 * align);
		free(p);
	}

	errno = 0;
	p = aligned_alloc(24, 48);
	check(p == NULL && errno == EINVAL,
	    "aligned_alloc refuses an alignment that is not a power of 2");

	memset(&ts, 0, sizeof(ts));
	now = time(NULL);
	check(timespec_get(&ts, TIME_UTC) == TIME_UTC,
	    "timespec_get(TIME_UTC) returns TIME_UTC");
	check(ts.tv_sec >= now && ts.tv_sec <= now + 2,
	    "timespec_get gives the time of the clock");
	check(ts.tv_nsec >= 0 && ts.tv_nsec < 1000000000L,
	    "timespec_get gives a valid nanosecond value");
	check(timespec_get(&ts, 0) == 0, "timespec_get refuses base 0");

	return fail;
}
