#include <sys/cdefs.h>
#include "namespace.h"

#include <sys/types.h>
#include <sys/module.h>
#include <sys/uio.h>
#include <errno.h>

/*
 * modctl(2). The MINIX kernel has no loadable modules: drivers and servers
 * are processes that RS starts. Thus MODCTL_STAT gives an empty list, and
 * the calls that load or unload a module are not supported.
 */
int
modctl(int cmd, void *arg)
{
	struct iovec *iov;

	switch (cmd) {
	case MODCTL_STAT:
		iov = arg;
		if (iov == NULL) {
			errno = EFAULT;
			return -1;
		}
		iov->iov_len = 0;
		return 0;
	case MODCTL_LOAD:
	case MODCTL_UNLOAD:
	case MODCTL_EXISTS:
		errno = ENOSYS;
		return -1;
	default:
		errno = EINVAL;
		return -1;
	}
}
