#include <sys/cdefs.h>
#include "namespace.h"

#include <sys/mman.h>

#include <errno.h>
#include <stdint.h>
#include <unistd.h>

/*
 * msync(2). VM has no writable shared mappings of files, so no mapping has
 * changes to write back: msync checks its arguments only.
 */
int _sys___msync13(void *, size_t, int);

#ifdef __weak_alias
__weak_alias(__msync13, _sys___msync13)
__weak_alias(___msync13, _sys___msync13)
#endif

int
_sys___msync13(void *addr, size_t len, int flags)
{

	if ((flags & ~(MS_ASYNC | MS_SYNC | MS_INVALIDATE)) != 0 ||
	    (flags & (MS_ASYNC | MS_SYNC)) == (MS_ASYNC | MS_SYNC) ||
	    ((uintptr_t)addr & (getpagesize() - 1)) != 0) {
		errno = EINVAL;
		return -1;
	}
	return 0;
}
