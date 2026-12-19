/*
 * mlock(2), munlock(2), mlockall(2) and munlockall(2).
 *
 * The VM server of MINIX does not page memory out to a disk: a page of a
 * process stays in physical memory until the process unmaps it or exits.
 * Thus all pages are always locked, and these calls only check their
 * arguments.
 */

#include <sys/cdefs.h>
#include "namespace.h"

#include <sys/mman.h>

#include <errno.h>
#include <stdint.h>

static int
check_range(const void *addr, size_t len)
{
	if ((uintptr_t)addr + len < (uintptr_t)addr) {
		errno = EINVAL;
		return -1;
	}
	return 0;
}

int
mlock(const void *addr, size_t len)
{
	return check_range(addr, len);
}

int
munlock(const void *addr, size_t len)
{
	return check_range(addr, len);
}

int
mlockall(int flags)
{
	if (flags == 0 || (flags & ~(MCL_CURRENT | MCL_FUTURE)) != 0) {
		errno = EINVAL;
		return -1;
	}
	return 0;
}

int
munlockall(void)
{
	return 0;
}
