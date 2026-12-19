/*
 * mlock(2), munlock(2), mlockall(2) and munlockall(2) are in libc.
 * OpenSSL 3 calls mlock for its secure heap.
 *
 * Root cause of the check: libc did not have the functions, thus programs
 * that use them did not link. The MINIX VM does not page out memory, thus
 * all memory is always locked: the functions check only their arguments.
 */
#include <sys/mman.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d: %s)\n", what, errno, strerror(errno));
	failures++;
}

int
main(void)
{
	size_t len = 2 * (size_t)getpagesize();
	char *p;

	p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE,
	    -1, 0);
	if (p == MAP_FAILED) {
		fail("mmap");
		return 1;
	}
	if (mlock(p, len) != 0)
		fail("mlock");
	if (munlock(p, len) != 0)
		fail("munlock");
	errno = 0;
	if (mlock((void *)(UINTPTR_MAX - 10), 100) != -1 || errno != EINVAL)
		fail("mlock of a range past the end of memory is not EINVAL");
	if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
		fail("mlockall");
	errno = 0;
	if (mlockall(0x100) != -1 || errno != EINVAL)
		fail("mlockall with an unknown flag is not EINVAL");
	if (munlockall() != 0)
		fail("munlockall");
	return failures != 0;
}
