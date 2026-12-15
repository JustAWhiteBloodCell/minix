#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <string.h>
#include <unistd.h>

ssize_t _sys_pread(int, void *, size_t, off_t);

#ifdef __weak_alias
__weak_alias(pread, _sys_pread)
__weak_alias(_pread, _sys_pread)
#endif

/*
 * VFS does the pread at position 'where' as one call: the file offset does not
 * change, also for the other threads that use the descriptor.
 */
ssize_t _sys_pread(int fd, void *buffer, size_t nbytes, off_t where)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readwrite.fd = fd;
	m.m_lc_vfs_readwrite.len = nbytes;
	m.m_lc_vfs_readwrite.buf = (vir_bytes)buffer;
	m.m_lc_vfs_readwrite.pos = where;
	m.m_lc_vfs_readwrite.flags = VFS_RW_POS;
	return(_syscall(VFS_PROC_NR, VFS_READ, &m));
}
