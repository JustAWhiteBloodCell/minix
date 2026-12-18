#include <sys/cdefs.h>
#include "namespace.h"

#include <sys/mman.h>

#include <lib.h>

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

/*
 * msync(2). VM writes the changes of the shared file mappings in the range
 * back to the file systems. The pages of a mapping are the pages of the block
 * cache, so MS_INVALIDATE has nothing to do.
 */
int _sys___msync13(void *, size_t, int);

#ifdef __weak_alias
__weak_alias(__msync13, _sys___msync13)
__weak_alias(___msync13, _sys___msync13)
#endif

int
_sys___msync13(void *addr, size_t len, int flags)
{
	message m;

	if ((flags & ~(MS_ASYNC | MS_SYNC | MS_INVALIDATE)) != 0 ||
	    (flags & (MS_ASYNC | MS_SYNC)) == (MS_ASYNC | MS_SYNC) ||
	    ((uintptr_t)addr & (getpagesize() - 1)) != 0) {
		errno = EINVAL;
		return -1;
	}

	memset(&m, 0, sizeof(m));
	m.m_mmap.addr = addr;
	m.m_mmap.len = len;
	m.m_mmap.flags = flags;

	return _syscall(VM_PROC_NR, VM_MSYNC, &m);
}
