/* The kernel call implemented in this file:
 *   m_type:	SYS_SETTLS
 *
 * The parameters for this kernel call are:
 *   m_lsys_krn_sys_settls.endpt	(process to change)
 *   m_lsys_krn_sys_settls.base		(new base of the TLS segment)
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

  proc_addr(proc_nr)->p_seg.p_tls_base = m_ptr->m_lsys_krn_sys_settls.base;
  return OK;
}

#endif /* USE_SETTLS */
