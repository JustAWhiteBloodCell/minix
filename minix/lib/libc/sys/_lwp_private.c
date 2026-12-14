#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <lwp.h>
#include <string.h>

/*
 * Set the TLS pointer of the calling thread. On i386 the kernel makes %gs
 * start at this address, and %gs:0 must hold the same address (TLS
 * variant II).
 */
void
_lwp_setprivate(void *ptr)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_settls.base = (vir_bytes)ptr;
	(void)_syscall(PM_PROC_NR, PM_SETTLS, &m);
}

void *
_lwp_getprivate(void)
{

	return __lwp_getprivate_fast();
}
