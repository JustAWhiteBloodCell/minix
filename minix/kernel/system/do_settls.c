/* The kernel call implemented in this file:
 *   m_type:	SYS_SETTLS
 *
 * The parameters for this kernel call are:
 *   m_lsys_krn_sys_settls.endpt	(process to change)
 *   m_lsys_krn_sys_settls.base		(new base of the TLS segment)
 *   m_lsys_krn_sys_settls.which	(SETTLS_FS, SETTLS_GS or SETTLS_GET_GS)
 */

#include "kernel/system.h"

#if USE_SETTLS

/*===========================================================================*
 *				do_settls				     *
 *===========================================================================*/
int do_settls(struct proc * caller, message * m_ptr)
{
/* Set the TLS base of a process. The kernel loads it into %gs when the
 * process runs next.
 */
  int proc_nr;

  if (!isokendpt(m_ptr->m_lsys_krn_sys_settls.endpt, &proc_nr))
	return EINVAL;
  if (iskerneln(proc_nr))
	return EPERM;

  switch (m_ptr->m_lsys_krn_sys_settls.which) {
  case SETTLS_FS:
	proc_addr(proc_nr)->p_seg.p_tls_base =
		m_ptr->m_lsys_krn_sys_settls.base;
	return OK;
#if defined(__x86_64__)
  case SETTLS_GS:
	/* A base that is not canonical makes the write of the MSR fault. */
	if (m_ptr->m_lsys_krn_sys_settls.base > 0x00007fffffffffffUL)
		return EINVAL;
	proc_addr(proc_nr)->p_seg.p_gs_base =
		m_ptr->m_lsys_krn_sys_settls.base;
	return OK;
  case SETTLS_GET_GS:
	m_ptr->m_lsys_krn_sys_settls.base = proc_addr(proc_nr)->p_seg.p_gs_base;
	return OK;
#endif
  default:
	return EINVAL;
  }
}

#endif /* USE_SETTLS */
