/* The kernel call implemented in this file:
 *   m_type:	SYS_VMCTL
 *
 * The message is m_lsys_krn_sys_vmctl: the process (who), the request
 * (param, VMCTL_*) and the fields of each request.
 */

#include "kernel/system.h"
#include "kernel/vm.h"
#include <assert.h>

#ifdef CONFIG_SMP
/*
 * Stop process p for VM: VM changes its page table. If p runs on another
 * CPU, that CPU stops it first.
 */
static void vminhibit_set(struct proc *p)
{
	if (p->p_cpu != cpuid)
		smp_schedule_vminhibit(p);
	else
		RTS_SET(p, RTS_VMINHIBIT);
}

static void vminhibit_clear(struct proc *p)
{
	RTS_UNSET(p, RTS_VMINHIBIT);
	if (p->p_misc_flags & MF_SENDA_VM_MISS) {
		struct priv *privp;
		p->p_misc_flags &= ~MF_SENDA_VM_MISS;
		privp = priv(p);
		try_deliver_senda(p, (asynmsg_t *) privp->s_asyntab,
						privp->s_asynsize);
	}
	/*
	 * We don't know whether kernel has the changed mapping
	 * installed to access userspace memory. And if so, on what CPU.
	 * More over we don't know what mapping has changed and how and
	 * therefore we must invalidate all mappings we have anywhere.
	 * Next time we map memory, we map it fresh.
	 */
	bits_fill(p->p_stale_tlb, CONFIG_MAX_CPUS);
}

/*
 * VM changes the page table of p. The threads of p use the same page table
 * (the same %cr3): stop them too, and make each CPU that has this page
 * table loaded flush its TLB before it returns to user mode. Else a thread
 * on another CPU can use a mapping that VM removed or made read-only.
 */
static void vminhibit_space_set(struct proc *p)
{
	struct proc *q;
	unsigned cpu;

	vminhibit_set(p);
	if (p->p_seg.p_cr3 == 0)
		return;		/* p has no page table yet */
	for (q = BEG_PROC_ADDR; q < END_PROC_ADDR; q++) {
		if (q == p || isemptyp(q) ||
		    q->p_seg.p_cr3 != p->p_seg.p_cr3 ||
		    RTS_ISSET(q, RTS_VMINHIBIT))
			continue;
		vminhibit_set(q);
		q->p_misc_flags |= MF_VMINHIBIT_SPACE;
	}
	for (cpu = 0; cpu < ncpus; cpu++) {
		struct proc *pt = get_cpu_var(cpu, ptproc);

		if (pt != NULL && pt->p_seg.p_cr3 == p->p_seg.p_cr3)
			get_cpu_var(cpu, tlb_flush_pending) = 1;
	}
}

/*
 * Return TRUE if process p cannot run before VM lets it: it waits for VM to
 * handle its page fault or its memory request, or for the reply of VM to
 * its SENDREC. No other process can make it runnable (a SENDREC does not
 * end for a signal).
 */
static int waits_for_vm(struct proc *p, struct proc *vm)
{
	if (RTS_ISSET(p, RTS_PAGEFAULT) || RTS_ISSET(p, RTS_VMREQUEST))
		return TRUE;
	return RTS_ISSET(p, RTS_RECEIVING) && !RTS_ISSET(p, RTS_SENDING) &&
	    (p->p_misc_flags & MF_REPLY_PEND) &&
	    p->p_getfrom_e == vm->p_endpoint;
}

/*
 * VM changes the page table of p, and p is the only process with that page
 * table. If p waits for VM, it need not stop: only the TLBs of the CPUs
 * that have the page table loaded must flush before p runs again. Return
 * TRUE then, and FALSE if p can run (the caller must stop it).
 */
static int vminhibit_try_flush(struct proc *p, struct proc *vm)
{
	unsigned cpu;

	if (p->p_seg.p_cr3 == 0 || !waits_for_vm(p, vm))
		return FALSE;
	for (cpu = 0; cpu < ncpus; cpu++) {
		struct proc *pt = get_cpu_var(cpu, ptproc);

		if (pt != NULL && pt->p_seg.p_cr3 == p->p_seg.p_cr3)
			get_cpu_var(cpu, tlb_flush_pending) = 1;
	}
	bits_fill(p->p_stale_tlb, CONFIG_MAX_CPUS);
	return TRUE;
}

static void vminhibit_space_clear(struct proc *p)
{
	struct proc *q;

	vminhibit_clear(p);
	for (q = BEG_PROC_ADDR; q < END_PROC_ADDR; q++) {
		if (!(q->p_misc_flags & MF_VMINHIBIT_SPACE) ||
		    q->p_seg.p_cr3 != p->p_seg.p_cr3)
			continue;
		q->p_misc_flags &= ~MF_VMINHIBIT_SPACE;
		vminhibit_clear(q);
	}
}
#endif /* CONFIG_SMP */

/*===========================================================================*
 *				do_vmctl				     *
 *===========================================================================*/
int do_vmctl(struct proc * caller, message * m_ptr)
{
  int proc_nr;
  mess_lsys_krn_sys_vmctl *m = &m_ptr->m_lsys_krn_sys_vmctl;
  endpoint_t ep = m->who;
  struct proc *p, *rp, **rpp, *target;

  if(ep == SELF) { ep = caller->p_endpoint; }

  if(!isokendpt(ep, &proc_nr)) {
	printf("do_vmctl: unexpected endpoint %d from VM\n", ep);
	return EINVAL;
  }

  p = proc_addr(proc_nr);

  switch(m->param) {
	case VMCTL_CLEAR_PAGEFAULT:
		assert(RTS_ISSET(p,RTS_PAGEFAULT));
		end_donation(p);
		RTS_UNSET(p, RTS_PAGEFAULT);
		return OK;
	case VMCTL_MEMREQ_GET:
		/* Send VM the information about the memory request. We can
		 * not simply send the first request on the list, because IPC
		 * filters may forbid VM from getting requests for particular
		 * sources. However, IPC filters are used only in rare cases.
		 */
		for (rpp = &vmrequest; *rpp != NULL;
		    rpp = &(*rpp)->p_vmrequest.nextrequestor) {
			rp = *rpp;

			assert(RTS_ISSET(rp, RTS_VMREQUEST));

			okendpt(rp->p_vmrequest.target, &proc_nr);
			target = proc_addr(proc_nr);

			/* Check against IPC filters. */
			if (!allow_ipc_filtered_memreq(rp, target))
				continue;

			/* Reply with request fields. */
			if (rp->p_vmrequest.req_type != VMPTYPE_CHECK)
				panic("VMREQUEST wrong type");

			m->target = rp->p_vmrequest.target;
			m->addr = rp->p_vmrequest.params.check.start;
			m->length = rp->p_vmrequest.params.check.length;
			m->flags = rp->p_vmrequest.params.check.writeflag;
			m->requestor = rp->p_endpoint;

			rp->p_vmrequest.vmresult = VMSUSPEND;

			/* Remove from request chain. */
			*rpp = rp->p_vmrequest.nextrequestor;

			return rp->p_vmrequest.req_type;
		}

		return ENOENT;

	case VMCTL_MEMREQ_REPLY:
		assert(RTS_ISSET(p, RTS_VMREQUEST));
		assert(p->p_vmrequest.vmresult == VMSUSPEND);
  		okendpt(p->p_vmrequest.target, &proc_nr);
		target = proc_addr(proc_nr);
		p->p_vmrequest.vmresult = m->value;
		assert(p->p_vmrequest.vmresult != VMSUSPEND);

		switch(p->p_vmrequest.type) {
		case VMSTYPE_KERNELCALL:
			/*
			 * we will have to resume execution of the kernel call
			 * as soon the scheduler picks up this process again
			 */
			p->p_misc_flags |= MF_KCALL_RESUME;
			break;
		case VMSTYPE_DELIVERMSG:
			assert(p->p_misc_flags & MF_DELIVERMSG);
			assert(p == target);
			assert(RTS_ISSET(p, RTS_VMREQUEST));
			break;
		case VMSTYPE_MAP:
			assert(RTS_ISSET(p, RTS_VMREQUEST));
			break;
		default:
			panic("strange request type: %d",p->p_vmrequest.type);
		}

		RTS_UNSET(p, RTS_VMREQUEST);
		return OK;

	case VMCTL_KERN_PHYSMAP:
	{
		phys_bytes addr, len;
		int r;

		if ((r = arch_phys_map(m->value, &addr, &len,
		    &m->flags)) == OK) {
			m->addr = addr;
			m->length = len;
		}
		return r;
	}
	case VMCTL_KERN_MAP_REPLY:
	{
		return arch_phys_map_reply(m->value, (vir_bytes) m->addr);
	}
	case VMCTL_VMINHIBIT_SET:
#ifdef CONFIG_SMP
		vminhibit_space_set(p);
#else
		RTS_SET(p, RTS_VMINHIBIT);
#endif
		return OK;
	case VMCTL_VMINHIBIT_TRY:
		/* VM tells that p is the only process with its page table. */
#ifdef CONFIG_SMP
		if (vminhibit_try_flush(p, priv_leader(caller)))
			return EALREADY;
		vminhibit_space_set(p);
#else
		RTS_SET(p, RTS_VMINHIBIT);
#endif
		return OK;
	case VMCTL_VMINHIBIT_CLEAR:
		/* The process does not run: its CPU need not know. */
		assert(RTS_ISSET(p, RTS_VMINHIBIT));
#ifdef CONFIG_SMP
		vminhibit_space_clear(p);
#else
		RTS_UNSET(p, RTS_VMINHIBIT);
#endif
		return OK;
	case VMCTL_CLEARMAPCACHE:
		/* VM says: forget about old mappings we have cached. */
		mem_clear_mapcache();
		return OK;
	case VMCTL_BOOTINHIBIT_CLEAR:
		RTS_UNSET(p, RTS_BOOTINHIBIT);
		return OK;
  }

  /* Try architecture-specific vmctls. */
  return arch_do_vmctl(m_ptr, p);
}
