/* The kernel call implemented in this file:
 *   m_type:	SYS_FORK
 *
 * The parameters for this kernel call are:
 *   m_lsys_krn_sys_fork.endpt		(parent, process that forked)
 *   m_lsys_krn_sys_fork.slot		(child's process table slot)
 *   m_lsys_krn_sys_fork.flags		(fork flags)
 *   m_krn_lsys_sys_fork.endpt		(endpoint of the child)
 *   m_krn_lsys_sys_fork.msgaddr	(new memory map for the child)
 */

#include "kernel/system.h"
#include "kernel/vm.h"
#include "kernel/clock.h"
#include <signal.h>
#include <string.h>
#include <assert.h>

#include <minix/endpoint.h>
#include <minix/u64.h>

#if USE_FORK

/*===========================================================================*
 *				free_dyn_priv				     *
 *===========================================================================*/
static int free_dyn_priv(void)
{
/* Tell whether a dynamic privilege structure is free. */
  struct priv *sp;

  for (sp = BEG_DYN_PRIV_ADDR; sp < END_DYN_PRIV_ADDR; ++sp)
	if (sp->s_proc_nr == NONE)
		return TRUE;
  return FALSE;
}

#ifdef CONFIG_SMP
/*===========================================================================*
 *				thread_cpu				     *
 *===========================================================================*/
static void thread_cpu(struct proc *rc)
{
/* Give new thread 'rc' of a system service the next CPU, in turn. A thread
 * of a receive pool then waits on a CPU of its own, and takes the requests
 * of the clients on that CPU (docs/service-threads.md). If SCHED schedules
 * the service, SCHED can give the thread another CPU.
 */
  static unsigned next;
  unsigned i, cpu;

  for (i = 0; i < ncpus; i++) {
	cpu = next++ % ncpus;
	if (cpu_is_ready(cpu)) {
		rc->p_cpu = cpu;
		rc->p_home_cpu = cpu;
		return;
	}
  }
}
#endif

/*===========================================================================*
 *				do_fork					     *
 *===========================================================================*/
int do_fork(struct proc * caller, message * m_ptr)
{
/* Handle sys_fork().
 * m_lsys_krn_sys_fork.endpt has forked.
 * The child is m_lsys_krn_sys_fork.slot.
 */
#if defined(__i386__) || defined(__x86_64__)
  char *old_fpu_save_area_p;
#endif
  register struct proc *rpc;		/* child process pointer */
  struct proc *rpp;			/* parent process pointer */
  int gen;
  int p_proc;
  int namelen;
  int own_thread;			/* the caller makes a thread of itself */

  if(!isokendpt(m_ptr->m_lsys_krn_sys_fork.endpt, &p_proc))
	return EINVAL;

  rpp = proc_addr(p_proc);
  rpc = proc_addr(m_ptr->m_lsys_krn_sys_fork.slot);
  if (isemptyp(rpp) || ! isemptyp(rpc)) return(EINVAL);

  /* VM makes a thread of itself (docs/vm-threads.md): no process does this
   * call for it. The thread is a copy of the slot that calls.
   */
  own_thread = (m_ptr->m_lsys_krn_sys_fork.flags & PFF_THREAD) &&
	priv_leader(caller) == rpp;
  if (own_thread)
	rpp = caller;

  assert(!(rpp->p_misc_flags & MF_DELIVERMSG));

  /* needs to be receiving so we know where the message buffer is */
  if(!own_thread && !RTS_ISSET(rpp, RTS_RECEIVING)) {
	printf("kernel: fork not done synchronously?\n");
	return EINVAL;
  }

  /* A thread of a system process needs a free privilege structure. Check
   * it before the child slot changes.
   */
  if ((m_ptr->m_lsys_krn_sys_fork.flags & PFF_THREAD) &&
	(priv(rpp)->s_flags & SYS_PROC) && !free_dyn_priv())
	return ENOSPC;

  /* make sure that the FPU context is saved in parent before copy */
  save_fpu(rpp);
  /* Copy parent 'proc' struct to child. And reinitialize some fields. */
  gen = _ENDPOINT_G(rpc->p_endpoint);
#if defined(__i386__) || defined(__x86_64__)
  old_fpu_save_area_p = rpc->p_seg.fpu_state;
#endif
  *rpc = *rpp;				/* copy 'proc' struct */
  proc_slot_use(rpc);
#if defined(__i386__) || defined(__x86_64__)
  rpc->p_seg.fpu_state = old_fpu_save_area_p;
  if(proc_used_fpu(rpp))
	memcpy(rpc->p_seg.fpu_state, rpp->p_seg.fpu_state, FPU_AREA_SIZE);
#endif
  if (own_thread) {
	/* The caller runs, the thread does not: it waits in a receive that
	 * no message ends. sys_exec() ends it, as for the other threads.
	 */
	rpc->p_rts_flags = RTS_RECEIVING;
	rpc->p_getfrom_e = NONE;
	rpc->p_misc_flags |= MF_REPLY_PEND;
	rpc->p_nextready = NULL;
  }
  /* The child does not take part in the calls of the parent, and no process
   * waits to send to it: the queue of the parent stays with the parent.
   */
  rpc->p_caller_q = NULL;
  rpc->p_q_link = NULL;
  rpc->p_call.d_to = NULL;
  rpc->p_donations = NULL;
  rpc->p_group_gifts = 0;
  rpc->p_requests = 0;
  memset(rpc->p_donors, 0, sizeof(rpc->p_donors));
  rpc->p_priority = rpc->p_base_priority;
  park_init(rpc);
  rpc->p_pool_next = NULL;
  rpc->p_reply_waiting = NULL;
  rpc->p_rwait_next = NULL;
  rpc->p_misc_flags &= ~(MF_POOL_RECV | MF_POOL_LISTED | MF_RWAIT_LISTED |
	MF_POOL_LEADER);

  if(++gen >= _ENDPOINT_MAX_GENERATION)	/* increase generation */
	gen = 1;			/* generation number wraparound */
  rpc->p_nr = m_ptr->m_lsys_krn_sys_fork.slot;	/* this was obliterated by copy */
  rpc->p_endpoint = _ENDPOINT(gen, rpc->p_nr);	/* new endpoint of slot */

  rpc->p_reg.retreg = 0;	/* child sees pid = 0 to know it is child */
  rpc->p_user_time = 0;		/* set all the accounting times to 0 */
  rpc->p_sys_time = 0;

  rpc->p_misc_flags &=
	~(MF_VIRT_TIMER | MF_PROF_TIMER | MF_SC_TRACE | MF_SPROF_SEEN | MF_STEP |
	MF_SIG_DELAY);
  rpc->p_virt_left = 0;		/* disable, clear the process-virtual timers */
  rpc->p_prof_left = 0;

  /* Mark process name as being a forked copy */
  namelen = strlen(rpc->p_name);
#define FORKSTR "*F"
  if(namelen+strlen(FORKSTR) < sizeof(rpc->p_name))
	strcat(rpc->p_name, FORKSTR);

  /* The child process is not runnable until its scheduler gives it a
   * quantum. A thread of a system process that the kernel schedules has no
   * scheduler: it gets the priority and the quantum size of the process,
   * and a full quantum.
   */
  reset_proc_accounting(rpc);
  if ((m_ptr->m_lsys_krn_sys_fork.flags & PFF_THREAD) &&
	(priv(rpp)->s_flags & SYS_PROC) && rpp->p_scheduler == NULL) {
	rpc->p_cpu_time_left = ms_2_cpu_time(rpc->p_quantum_size_ms);
  } else {
	RTS_SET(rpc, RTS_NO_QUANTUM);
	rpc->p_cpu_time_left = 0;
  }
  rpc->p_cycles = 0;
  rpc->p_kcall_cycles = 0;
  rpc->p_kipc_cycles = 0;

  rpc->p_tick_cycles = 0;
  cpuavg_init(&rpc->p_cpuavg);

  /* If the parent is a privileged process, take away the privileges from the 
   * child process and inhibit it from running by setting the NO_PRIV flag.
   * The caller should explicitly set the new privileges before executing.
   */
  if (priv(rpp)->s_flags & SYS_PROC) {
      /* A thread gets a copy of the privileges of the process. The check
       * above makes sure that get_thread_priv() does not fail.
       */
      if (m_ptr->m_lsys_krn_sys_fork.flags & PFF_THREAD) {
	  if (get_thread_priv(rpc, rpp) != OK)
		panic("do_fork: no privilege structure for a thread");
#ifdef CONFIG_SMP
	  thread_cpu(rpc);
#endif
      } else {
	  rpc->p_priv = priv_addr(USER_PRIV_ID);
	  rpc->p_rts_flags |= RTS_NO_PRIV;
      }
  }

  /* Calculate endpoint identifier, so caller knows what it is. */
  m_ptr->m_krn_lsys_sys_fork.endpt = rpc->p_endpoint;
  m_ptr->m_krn_lsys_sys_fork.msgaddr = rpp->p_delivermsg_vir;

  /* Don't schedule process in VM mode until it has a new pagetable. */
  if(m_ptr->m_lsys_krn_sys_fork.flags & PFF_VMINHIBIT) {
  	RTS_SET(rpc, RTS_VMINHIBIT);
  }

  /* 
   * Only one in group should have RTS_SIGNALED, child doesn't inherit tracing.
   * PM can stop the parent while VM makes the child: this stop is not for the
   * child.
   */
  RTS_UNSET(rpc, (RTS_SIGNALED | RTS_SIG_PENDING | RTS_P_STOP |
	RTS_PROC_STOP));
  (void) sigemptyset(&rpc->p_pending);
  rpc->p_fault.signo = 0;

#if defined(__i386__) || defined(__x86_64__)
  rpc->p_seg.p_cr3 = 0;
  rpc->p_seg.p_cr3_v = NULL;
#elif defined(__arm__)
  rpc->p_seg.p_ttbr = 0;
  rpc->p_seg.p_ttbr_v = NULL;
#endif

  return OK;
}

#endif /* USE_FORK */
