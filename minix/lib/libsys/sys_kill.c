#include "syslib.h"

int sys_kill(proc_ep, signr)
endpoint_t proc_ep;		/* which proc_ep has exited */
int signr;			/* signal number: 1 - 16 */
{
/* A proc_ep has to be signaled via PM.  Tell the kernel. */
  message m;

  m.m_sigcalls.endpt = proc_ep;
  m.m_sigcalls.sig = signr;
  m.m_sigcalls.code = 0;
  m.m_sigcalls.addr = 0;
  return(_kernel_call(SYS_KILL, &m));
}


/*===========================================================================*
 *				sys_killfault				     *
 *===========================================================================*/
int sys_killfault(endpoint_t proc_ep, int signr, int code, vir_bytes addr)
{
/* Signal a fault of proc_ep, for example a page fault that VM cannot
 * resolve. The handler of the process gets code as si_code and addr as
 * si_addr in its siginfo_t (SA_SIGINFO). The code must not be 0.
 */
  message m;

  m.m_sigcalls.endpt = proc_ep;
  m.m_sigcalls.sig = signr;
  m.m_sigcalls.code = code;
  m.m_sigcalls.addr = addr;
  return(_kernel_call(SYS_KILL, &m));
}
