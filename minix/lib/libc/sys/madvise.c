/*
 * madvise(2) and posix_madvise(3). The advice tells VM how a program uses
 * its memory. VM does not read ahead and does not free pages on advice,
 * thus the calls check the arguments and do nothing more. This is correct
 * for each advice: MADV_DONTNEED and MADV_FREE allow VM to discard the
 * pages, and they do not oblige it.
 */
#include <sys/cdefs.h>
#include "namespace.h"

#include <sys/mman.h>

#include <errno.h>
#include <stdint.h>
#include <unistd.h>

static int
advice_check(void *addr, size_t len, int advice)
{
	if ((uintptr_t)addr % (uintptr_t)getpagesize() != 0)
		return EINVAL;
	if ((uintptr_t)addr + len < (uintptr_t)addr)
		return EINVAL;
	switch (advice) {
	case MADV_NORMAL:
	case MADV_RANDOM:
	case MADV_SEQUENTIAL:
	case MADV_WILLNEED:
	case MADV_DONTNEED:
	case MADV_SPACEAVAIL:
	case MADV_FREE:
		return 0;
	default:
		return EINVAL;
	}
}

int
madvise(void *addr, size_t len, int advice)
{
	int r;

	if ((r = advice_check(addr, len, advice)) != 0) {
		errno = r;
		return -1;
	}
	return 0;
}

int
posix_madvise(void *addr, size_t len, int advice)
{
	if (advice > POSIX_MADV_DONTNEED)
		return EINVAL;
	return advice_check(addr, len, advice);
}
