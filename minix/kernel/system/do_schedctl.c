#include "kernel/system.h"
#include <minix/endpoint.h>

/*===========================================================================*
 *			          sched_threads			     *
 *===========================================================================*/
static void sched_threads(struct proc *p, int priority, int quantum)
{
/* The kernel schedules system process 'p'. Give its threads that the kernel
 * also schedules the same priority and quantum. A service can make threads
 * before RS gives its scheduling to the kernel (VFS does this while it
 * starts), and sys_fork() gave these threads the values of that time. The
 * threads keep their CPUs.
 */
	struct proc *t;

	for (t = BEG_USER_ADDR; t < END_PROC_ADDR; t++) {
		if (t == p || isemptyp(t) || priv(t) == NULL ||
		    priv(t)->s_leader != proc_nr(p) || t->p_scheduler != NULL)
			continue;
		(void) sched_proc(t, priority, quantum, -1, FALSE);
	}
}

/*===========================================================================*
 *			          do_schedctl			     *
 *===========================================================================*/
int do_schedctl(struct proc * caller, message * m_ptr)
{
	struct proc *p;
	uint32_t flags;
	int priority, quantum, cpu;
	int proc_nr;
	int r;

	/* check parameter validity */
	flags = m_ptr->m_lsys_krn_schedctl.flags;
	if (flags & ~SCHEDCTL_FLAG_KERNEL) {
		printf("do_schedctl: flags 0x%x invalid, caller=%d\n", 
			flags, caller - proc);
		return EINVAL;
	}

	if (!isokendpt(m_ptr->m_lsys_krn_schedctl.endpoint, &proc_nr))
		return EINVAL;

	p = proc_addr(proc_nr);

	if ((flags & SCHEDCTL_FLAG_KERNEL) == SCHEDCTL_FLAG_KERNEL) {
		/* the kernel becomes the scheduler and starts 
		 * scheduling the process.
		 */
		priority = m_ptr->m_lsys_krn_schedctl.priority;
		quantum = m_ptr->m_lsys_krn_schedctl.quantum;
		cpu = m_ptr->m_lsys_krn_schedctl.cpu;

		/* Try to schedule the process. */
		if((r = sched_proc(p, priority, quantum, cpu, FALSE)) != OK)
			return r;
		p->p_scheduler = NULL;
		sched_threads(p, priority, quantum);
	} else {
		/* the caller becomes the scheduler */
		p->p_scheduler = caller;
	}

	return(OK);
}
