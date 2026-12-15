#define _MINIX_SYSTEM	1

#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <minix/endpoint.h>

#include <sys/lwpctl.h>

#include <errno.h>
#include <lwp.h>

/*
 * Give the lwpctl structure of the calling thread. The kernel keeps one
 * structure for each process slot in a read-only page that all processes
 * share, and writes the CPU of the slot (lc_curcpu) and the number of
 * context switches (lc_pctr) in it.
 */
int
_lwp_ctl(int features, struct lwpctl **address)
{
	struct minix_kerninfo *ki;
	lwpid_t self;

	if (features & ~(LWPCTL_FEATURE_CURCPU | LWPCTL_FEATURE_PCTR)) {
		errno = EINVAL;
		return -1;
	}
	ki = get_minix_kerninfo();
	if (!(ki->ki_flags & MINIX_KIF_USERINFO) ||
	    !KUSERINFO_HAS_FIELD(ki->kuserinfo, kui_lwpctl) ||
	    ki->kuserinfo->kui_lwpctl == NULL) {
		errno = ENOSYS;
		return -1;
	}
	if ((self = _lwp_self()) <= 0)
		return -1;
	*address = &ki->kuserinfo->kui_lwpctl[_ENDPOINT_P(self)];
	return 0;
}
