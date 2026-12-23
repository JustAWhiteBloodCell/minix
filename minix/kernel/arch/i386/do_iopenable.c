/* The kernel call implemented in this file:
 *   m_type:	SYS_IOPENABLE
 *
 * The parameters for this kernel call are:
 *   m_lsys_krn_sys_iopenable.endpt	(process to give I/O Protection Level bits)
 */

#include "kernel/system.h"
#include <minix/endpoint.h>

#include "arch_proto.h"

/*===========================================================================*
 *			        do_iopenable				     *
 *===========================================================================*/
int do_iopenable(struct proc * caller, message * m_ptr)
{
/* Give a process the I/O privilege level of user processes, so that it can
 * use the port instructions. The level of a system process belongs to the
 * process, not to one thread: the kernel gives it to the thread that the
 * call names, and records it in the privileges of the process (s_iopl). A
 * new thread gets the level at sys_exec() (arch_proc_init()). A thread
 * that existed before gets it at its first port instruction (exception()).
 * The kernel does not change the registers of the other threads here: a
 * thread that runs on a different CPU writes its registers over them at
 * its next kernel entry.
 */
  int proc_nr;
  struct proc *rp;

  if (m_ptr->m_lsys_krn_sys_iopenable.endpt == SELF) {
	okendpt(caller->p_endpoint, &proc_nr);
  } else if(!isokendpt(m_ptr->m_lsys_krn_sys_iopenable.endpt, &proc_nr))
	return(EINVAL);
  rp = proc_addr(proc_nr);
  enable_iop(rp);
  if (priv(rp)->s_flags & SYS_PROC)
	priv(priv_leader(rp))->s_iopl = TRUE;
  return(OK);
}
