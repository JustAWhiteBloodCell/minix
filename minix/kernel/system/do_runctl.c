/* The kernel call implemented in this file:
 *   m_type:	SYS_RUNCTL
 *
 * The parameters for this kernel call are:
 *    m1_i1:	RC_ENDPT	process number to control
 *    m1_i2:	RC_ACTION	stop or resume the process
 *    m1_i3:	RC_FLAGS	request flags
 */

#include "kernel/system.h"
#include <assert.h>

#if USE_RUNCTL

/*
 * Tell if process 'rp' waits for the reply of a call to 'server', which has
 * received the call.
 */
static int waits_for_reply(struct proc *rp, struct proc *server)
{
  return !RTS_ISSET(rp, RTS_SENDING) && RTS_ISSET(rp, RTS_RECEIVING) &&
	(rp->p_misc_flags & MF_REPLY_PEND) &&
	rp->p_getfrom_e == ipc_proc(server)->p_endpoint;
}

/*
 * With RC_DELAY, a process that is queued sending or that is stopped for
 * system call tracing must not get RTS_PROC_STOP. With RC_DELAY_REPLY, this is
 * also true for a process that waits for a reply of the caller. Then set
 * MF_SIG_DELAY and return TRUE. Without RC_DELAY_REPLY, the caller knows the
 * call for which the process waits: this ends an earlier delay for the reply.
 */
static int delay_stop(struct proc *caller, struct proc *rp, int flags)
{
  if (!(flags & RC_DELAY))
	return FALSE;

  if (RTS_ISSET(rp, RTS_SENDING) || (rp->p_misc_flags & MF_SC_DEFER))
	rp->p_misc_flags |= MF_SIG_DELAY;
  else if (waits_for_reply(rp, caller)) {
	if (flags & RC_DELAY_REPLY)
		rp->p_misc_flags |= MF_SIG_DELAY;
	else
		rp->p_misc_flags &= ~MF_SIG_DELAY;
  }

  return (rp->p_misc_flags & MF_SIG_DELAY) != 0;
}

/*===========================================================================*
 *				  do_runctl				     *
 *===========================================================================*/
int do_runctl(struct proc * caller, message * m_ptr)
{
/* Control a process's RTS_PROC_STOP flag. Used for process management.
 * If the process is queued sending a message or stopped for system call
 * tracing, and the RC_DELAY request flag is given, set MF_SIG_DELAY instead
 * of RTS_PROC_STOP, and send a SIGSNDELAY signal later when the process is done
 * sending (ending the delay). Used by PM for safe signal delivery.
 *
 * With RC_DELAY_REPLY, the same applies to a process that waits for the reply
 * of the caller. A server with threads uses this flag: a thread can have
 * received a call of the process that it has not handled yet. The signal then
 * comes when the process has the reply (switch_to_user()).
 */
  int proc_nr, action, flags;
  register struct proc *rp;

  /* Extract the message parameters and do sanity checking. */
  if (!isokendpt(m_ptr->RC_ENDPT, &proc_nr)) return(EINVAL);
  if (iskerneln(proc_nr)) return(EPERM);
  rp = proc_addr(proc_nr);

  action = m_ptr->RC_ACTION;
  flags = m_ptr->RC_FLAGS;

  /* Is the target sending or syscall-traced? Then set MF_SIG_DELAY instead.
   * Do this only when the RC_DELAY flag is set in the request flags field.
   * The process will not become runnable before PM has called SYS_ENDKSIG.
   * Note that asynchronous messages are not covered: a process using SENDA
   * should not also install signal handlers *and* expect POSIX compliance.
   */

  if (action == RC_STOP && delay_stop(caller, rp, flags))
	return (EBUSY);

  /* Either set or clear the stop flag. */
  switch (action) {
  case RC_STOP:
#if CONFIG_SMP
	  /* check if we must stop a process on a different CPU */
	  if (rp->p_cpu != cpuid) {
		  smp_schedule_stop_proc(rp);
		  /*
		   * smp_schedule_stop_proc() releases the big kernel lock
		   * while it waits for the other CPU. In that time, the
		   * process can enter the kernel and start to send. Thus do
		   * the RC_DELAY check again.
		   */
		  if (delay_stop(caller, rp, flags)) {
			  RTS_UNSET(rp, RTS_PROC_STOP);
			  return (EBUSY);
		  }
		  break;
	  }
#endif
	  RTS_SET(rp, RTS_PROC_STOP);
	break;
  case RC_RESUME:
	assert(RTS_ISSET(rp, RTS_PROC_STOP));
	RTS_UNSET(rp, RTS_PROC_STOP);
	break;
  default:
	return(EINVAL);
  }

  /* A stop ends a park with EINTR, as for a call that waits in PM. */
  if (action == RC_STOP)
	park_stop(rp);

  return(OK);
}

#endif /* USE_RUNCTL */

