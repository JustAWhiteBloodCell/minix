#include <sys/cdefs.h>
#include <lib.h>
#include "namespace.h"

#include <errno.h>
#include <limits.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

/* setrlimit(2): PM keeps RLIMIT_CORE, and VFS keeps RLIMIT_NOFILE. The
 * system does not apply the other limits; the call accepts them and does
 * nothing.
 */
int setrlimit(int resource, const struct rlimit *rlp)
{
	message m;

	if (resource == RLIMIT_CORE) {
		memset(&m, 0, sizeof(m));
		m.m_lc_pm_rlimit.resource = resource;
		m.m_lc_pm_rlimit.cur = rlp->rlim_cur;
		m.m_lc_pm_rlimit.max = rlp->rlim_max;
		m.m_lc_pm_rlimit.set = 1;
		return _syscall(PM_PROC_NR, PM_RLIMIT, &m) < 0 ? -1 : 0;
	}
	if (resource == RLIMIT_NOFILE) {
		memset(&m, 0, sizeof(m));
		m.m_lc_vfs_rlimit.resource = resource;
		m.m_lc_vfs_rlimit.cur = rlp->rlim_cur;
		m.m_lc_vfs_rlimit.max = rlp->rlim_max;
		m.m_lc_vfs_rlimit.set = 1;
		return _syscall(VFS_PROC_NR, VFS_RLIMIT, &m) < 0 ? -1 : 0;
	}

	switch (resource)
	{
		case RLIMIT_CPU:
		case RLIMIT_FSIZE:
		case RLIMIT_DATA:
		case RLIMIT_STACK:
		case RLIMIT_RSS:
		case RLIMIT_MEMLOCK:
		case RLIMIT_NPROC:
		case RLIMIT_SBSIZE:
		case RLIMIT_AS:
		/* case RLIMIT_VMEM: Same as RLIMIT_AS */
		case RLIMIT_NTHR:
			break;

		default:
			errno = EINVAL;
			return -1;
	}		

	return 0;
}
