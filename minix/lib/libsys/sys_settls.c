#include "syslib.h"

#include <string.h>

int sys_settls(endpoint_t proc_ep, vir_bytes base)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_krn_sys_settls.endpt = proc_ep;
	m.m_lsys_krn_sys_settls.base = base;

	return(_kernel_call(SYS_SETTLS, &m));
}

/* Set (SETTLS_GS) or get (SETTLS_GET_GS) the base of %gs of a process. */
int sys_setgsbase(endpoint_t proc_ep, int which, vir_bytes *base)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lsys_krn_sys_settls.endpt = proc_ep;
	m.m_lsys_krn_sys_settls.base = *base;
	m.m_lsys_krn_sys_settls.which = which;

	r = _kernel_call(SYS_SETTLS, &m);
	*base = m.m_lsys_krn_sys_settls.base;
	return r;
}
