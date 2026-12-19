/*
 * libfbsdkpi: the VM parameters of amd64, with the direct map of the shim.
 * A process has no direct map of all physical memory. The direct map of
 * the shim has the pages of the shim only (vmpage.c): PHYS_TO_DMAP() gives
 * the address of a page in its chunk. This file replaces
 * sys/amd64/include/vmparam.h, and includes it as
 * amd64/include/vmparam.h.
 */
#ifndef __MACHINE_VMPARAM_H__
#define	__MACHINE_VMPARAM_H__

#include <amd64/include/vmparam.h>

int		fbsdkpi_phys_in_dmap(__vm_paddr_t pa);
int		fbsdkpi_virt_in_dmap(__vm_offset_t va);
__vm_offset_t	fbsdkpi_phys_to_dmap(__vm_paddr_t pa);
__vm_paddr_t	fbsdkpi_dmap_to_phys(__vm_offset_t va);

#undef	PHYS_IN_DMAP
#undef	VIRT_IN_DMAP
#undef	PHYS_TO_DMAP
#undef	DMAP_TO_PHYS
#define	PHYS_IN_DMAP(pa)	fbsdkpi_phys_in_dmap(pa)
#define	VIRT_IN_DMAP(va)	fbsdkpi_virt_in_dmap(va)
#define	PHYS_TO_DMAP(pa)	fbsdkpi_phys_to_dmap(pa)
#define	DMAP_TO_PHYS(va)	fbsdkpi_dmap_to_phys(va)

#endif /* !__MACHINE_VMPARAM_H__ */
