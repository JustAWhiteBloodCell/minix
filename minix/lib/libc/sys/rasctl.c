#include <sys/cdefs.h>
#include "namespace.h"

#include <sys/types.h>
#include <sys/ras.h>

#include <errno.h>

/*
 * rasctl(2). The MINIX kernel has no restartable atomic sequences: as on
 * NetBSD ports without them, the call fails with EOPNOTSUPP and programs use
 * atomic instructions.
 */
int
rasctl(void *addr, size_t len, int op)
{

	errno = EOPNOTSUPP;
	return -1;
}
