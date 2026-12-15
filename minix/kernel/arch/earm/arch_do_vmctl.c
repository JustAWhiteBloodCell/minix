/* The kernel call implemented in this file:
 *   m_type:	SYS_VMCTL
 *
 * The message is m_lsys_krn_sys_vmctl (see kernel/system/do_vmctl.c).
 */

#include "kernel/system.h"
#include <assert.h>
#include <minix/type.h>

#include "arch_proto.h"

static void set_ttbr(struct proc *p, u32_t ttbr, u32_t *v)
{
	/* Set process TTBR. */
	p->p_seg.p_ttbr = ttbr;
	assert(p->p_seg.p_ttbr);
	p->p_seg.p_ttbr_v = v;
	if(p == get_cpulocal_var(ptproc)) {
		write_ttbr0(p->p_seg.p_ttbr);
	}
	if(p->p_nr == VM_PROC_NR) {
		if (arch_enable_paging(p) != OK)
			panic("arch_enable_paging failed");
	}
	RTS_UNSET(p, RTS_VMINHIBIT);
}

/*===========================================================================*
 *				arch_do_vmctl				     *
 *===========================================================================*/
int arch_do_vmctl(
  register message *m_ptr,	/* pointer to request message */
  struct proc *p
)
{
  switch(m_ptr->m_lsys_krn_sys_vmctl.param) {
	case VMCTL_GET_PDBR:
		/* Get process page directory base reg (TTBR). */
		m_ptr->m_lsys_krn_sys_vmctl.value = p->p_seg.p_ttbr;
		return OK;
	case VMCTL_SETADDRSPACE:
		set_ttbr(p, m_ptr->m_lsys_krn_sys_vmctl.value,
		    (u32_t *)(uintptr_t) m_ptr->m_lsys_krn_sys_vmctl.addr);
		return OK;
	case VMCTL_FLUSHTLB:
	{
		reload_ttbr0();
		return OK;
	}
  }

  printf("arch_do_vmctl: strange param %d\n", m_ptr->m_lsys_krn_sys_vmctl.param);
  return EINVAL;
}
