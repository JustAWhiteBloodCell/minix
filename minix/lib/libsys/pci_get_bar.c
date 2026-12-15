/*
pci_get_bar.c
*/

#include "pci.h"
#include "syslib.h"
#include <minix/sysutil.h>

/*===========================================================================*
 *				pci_get_bar				     *
 *===========================================================================*/
int pci_get_bar(int devind, int port, phys_bytes *base, phys_bytes *size,
	int *ioflag)
{
/* Get the base and the size of a BAR. Return EINVAL for a BAR that is not
 * complete, and for a BAR above the physical addresses of this system
 * (a 64-bit BAR above 4 GB on a 32-bit system).
 */
	int r;
	message m;

	m.m_type= BUSC_PCI_GET_BAR;
	m.m_lsys_pci_busc_get_bar.devind = devind;
	m.m_lsys_pci_busc_get_bar.port = port;

	r= ipc_sendrec(pci_procnr, &m);
	if (r != 0)
		panic("pci_get_bar: can't talk to PCI: %d", r);

	if (m.m_type == 0)
	{
		uint64_t b = m.m_pci_lsys_busc_get_bar.base;
		uint64_t s = m.m_pci_lsys_busc_get_bar.size;

		if ((phys_bytes)b != b || (phys_bytes)s != s ||
		    (phys_bytes)(b + s) < (phys_bytes)b)
			return EINVAL;
		*base= b;
		*size= s;
		*ioflag= m.m_pci_lsys_busc_get_bar.flags;
	}
	return m.m_type;
}

