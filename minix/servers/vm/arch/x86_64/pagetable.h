#ifndef _PAGETABLE_H
#define _PAGETABLE_H 1

#include <stdint.h>
#include <machine/vm.h>

#include "vm.h"

/* Mapping flags. */
#define PTF_WRITE	I386_VM_WRITE
#define PTF_READ	I386_VM_READ
#define PTF_PRESENT	I386_VM_PRESENT
#define PTF_USER	I386_VM_USER
#define PTF_GLOBAL	I386_VM_GLOBAL
#define PTF_NOCACHE	(I386_VM_PWT | I386_VM_PCD)
/* PAT entry 1: the kernel sets it to write-combining (IA32_PAT_LO). */
#define PTF_WRITECOMB	I386_VM_PWT

#define ARCH_VM_PTE_PRESENT	I386_VM_PRESENT
#define ARCH_VM_PTE_USER	I386_VM_USER
#define ARCH_VM_PTE_RW		I386_VM_WRITE
#define ARCH_VM_ADDR_MASK	X86_64_VM_ADDR_MASK

/* For arch-specific PT routines to check if no bits outside
 * the regular flags are set.
 */
#define PTF_ALLFLAGS   (PTF_READ|PTF_WRITE|PTF_PRESENT|PTF_USER|PTF_GLOBAL|PTF_NOCACHE)

#define PFERR_NOPAGE(e)	(!((e) & I386_VM_PFE_P))
#define PFERR_PROT(e)	(((e) & I386_VM_PFE_P))
#define PFERR_WRITE(e)	((e) & I386_VM_PFE_W)
#define PFERR_READ(e)	(!((e) & I386_VM_PFE_W))

#define VM_PAGE_SIZE	I386_PAGE_SIZE

/* The direct map of VM: physical address <-> address in VM. */
#define DMAP(phys)	((void *) (X86_64_VM_DMAP_BASE + (phys_bytes) (phys)))
#define DMAP_PHYS(v)	((phys_bytes) ((vir_bytes) (v) - X86_64_VM_DMAP_BASE))
#define IS_DMAP(v)	((vir_bytes) (v) >= X86_64_VM_DMAP_BASE && \
	(vir_bytes) (v) < X86_64_VM_DMAP_BASE + (1ULL << X86_64_VM_PML4_SHIFT))

#endif
