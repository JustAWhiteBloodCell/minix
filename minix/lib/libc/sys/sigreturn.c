#include "namespace.h"

#include <sys/cdefs.h>
#include <lib.h>

#include <string.h>
#include <assert.h>
#include <signal.h>
#include <string.h>
#include <sys/signal.h>
#include <machine/signal.h>

int sigreturn(struct sigcontext *scp)
{
  sigset_t set;

  /* Each thread needs its own message: more than one thread can return from a
   * handler at the same time. The message is on the stack. PM replies to it
   * after the kernel restored the registers, but the thread does not run
   * before it has the reply, thus nothing else uses this part of the stack
   * yet. The exception is the frame of a new signal: PM can make one frame
   * before the reply, in the place of the old frame (see signals_itself() in
   * PM). The stack of this function starts at the end of the old frame. 'gap'
   * keeps the message out of that frame.
   */
  struct {
	message m;		/* at the lower address */
	char gap[128];
  } s;

  /* Protect against race conditions by blocking all interrupts. */
  sigfillset(&set);		/* splhi */
  sigprocmask(SIG_SETMASK, &set, NULL);

  memset(&s, 0, sizeof(s));
  s.m.m_lc_pm_sigset.set = scp->sc_mask;
  s.m.m_lc_pm_sigset.ctx = (vir_bytes)scp;
  return(_syscall(PM_PROC_NR, PM_SIGRETURN, &s.m)); /* normally doesn't return */
}
