/*
pci_msi.c

Message signaled interrupts (MSI) of PCI devices.
*/

#include "pci.h"
#include "syslib.h"
#include <minix/sysutil.h>
#include <machine/pci.h>

/* The capability list has at most this number of entries. */
#define CAP_MAX		48

/*===========================================================================*
 *				pci_find_cap				     *
 *===========================================================================*/
int pci_find_cap(int devind, int type)
{
/* Return the offset of the capability 'type' of a device, or 0. */
	int cap, n;

	if (!(pci_attr_r16(devind, PCI_SR) & PSR_CAPPTR))
		return 0;

	cap = pci_attr_r8(devind, PCI_CAPPTR) & ~3;
	for (n = 0; cap != 0 && n < CAP_MAX; n++) {
		if (pci_attr_r8(devind, cap + CAP_TYPE) == type)
			return cap;
		cap = pci_attr_r8(devind, cap + CAP_NEXT) & ~3;
	}
	return 0;
}

/*===========================================================================*
 *				pci_msi_enable				     *
 *===========================================================================*/
int pci_msi_enable(int devind, int *irq)
{
/* Make a device send its interrupts as one MSI, and disable its INTx line.
 * Return the IRQ of the MSI in 'irq', for sys_irqsetpolicy(). Return ENOSYS
 * if the device or the system cannot use MSI: the device then keeps its INTx
 * line.
 */
	u32_t addr, data;
	u16_t ctrl;
	int cap, r;

	if ((cap = pci_find_cap(devind, CAP_T_MSI)) == 0)
		return ENOSYS;

	if ((r = sys_irqmsialloc(irq, &addr, &data)) != OK)
		return r;

	/* One message only. */
	ctrl = pci_attr_r16(devind, cap + CAP_MSI_CTRL);
	ctrl &= ~(MSI_CTRL_EN | MSI_CTRL_MME);
	pci_attr_w16(devind, cap + CAP_MSI_CTRL, ctrl);

	pci_attr_w32(devind, cap + CAP_MSI_ADDR, addr);
	if (ctrl & MSI_CTRL_64) {
		pci_attr_w32(devind, cap + CAP_MSI_ADDR_HI, 0);
		pci_attr_w16(devind, cap + CAP_MSI_DATA64, data);
	} else
		pci_attr_w16(devind, cap + CAP_MSI_DATA32, data);

	pci_attr_w16(devind, cap + CAP_MSI_CTRL, ctrl | MSI_CTRL_EN);
	pci_attr_w16(devind, PCI_CR,
	    pci_attr_r16(devind, PCI_CR) | PCI_CR_INTX_DIS);
	return OK;
}

/*===========================================================================*
 *				pci_msi_disable				     *
 *===========================================================================*/
int pci_msi_disable(int devind, int irq)
{
/* Stop the MSI of a device, enable its INTx line again, and release the IRQ
 * of pci_msi_enable().
 */
	int cap;

	if ((cap = pci_find_cap(devind, CAP_T_MSI)) != 0)
		pci_attr_w16(devind, cap + CAP_MSI_CTRL,
		    pci_attr_r16(devind, cap + CAP_MSI_CTRL) & ~MSI_CTRL_EN);
	pci_attr_w16(devind, PCI_CR,
	    pci_attr_r16(devind, PCI_CR) & ~PCI_CR_INTX_DIS);

	return sys_irqmsifree(irq);
}
