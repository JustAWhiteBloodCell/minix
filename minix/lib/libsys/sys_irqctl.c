#include "syslib.h"

#include <string.h>

/*===========================================================================*
 *                               sys_irqctl				     *
 *===========================================================================*/
int sys_irqctl(req, irq_vec, policy, hook_id)
int req;				/* IRQ control request */
int irq_vec;				/* IRQ vector to control */
int policy;				/* bit mask for policy flags */
int *hook_id;				/* ID of IRQ hook at kernel */
{
    message m_irq;
    int s;
    
    m_irq.m_type = SYS_IRQCTL;
    m_irq.m_lsys_krn_sys_irqctl.request = req;
    m_irq.m_lsys_krn_sys_irqctl.vector = irq_vec;
    m_irq.m_lsys_krn_sys_irqctl.policy = policy;
    m_irq.m_lsys_krn_sys_irqctl.hook_id = *hook_id;
    
    s = _kernel_call(SYS_IRQCTL, &m_irq);
    if (req == IRQ_SETPOLICY) *hook_id = m_irq.m_krn_lsys_sys_irqctl.hook_id;
    return(s);
}

/*===========================================================================*
 *                               sys_irqmsialloc			     *
 *===========================================================================*/
int sys_irqmsialloc(int *irq, u32_t *msi_addr, u32_t *msi_data)
{
/* Get an IRQ for a message signaled interrupt (MSI), and the address and the
 * data that the device must write to send it.
 */
    message m_irq;
    int s;

    memset(&m_irq, 0, sizeof(m_irq));
    m_irq.m_type = SYS_IRQCTL;
    m_irq.m_lsys_krn_sys_irqctl.request = IRQ_MSI_ALLOC;

    if ((s = _kernel_call(SYS_IRQCTL, &m_irq)) != OK)
	return s;
    *irq = m_irq.m_krn_lsys_sys_irqctl.irq;
    *msi_addr = m_irq.m_krn_lsys_sys_irqctl.msi_addr;
    *msi_data = m_irq.m_krn_lsys_sys_irqctl.msi_data;
    return OK;
}

/*===========================================================================*
 *                               sys_irqmsifree				     *
 *===========================================================================*/
int sys_irqmsifree(int irq)
{
/* Release an IRQ of sys_irqmsialloc(), and the hooks on it. */
    message m_irq;

    memset(&m_irq, 0, sizeof(m_irq));
    m_irq.m_type = SYS_IRQCTL;
    m_irq.m_lsys_krn_sys_irqctl.request = IRQ_MSI_FREE;
    m_irq.m_lsys_krn_sys_irqctl.vector = irq;

    return _kernel_call(SYS_IRQCTL, &m_irq);
}
