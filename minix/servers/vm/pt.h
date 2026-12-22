
#ifndef _PT_H
#define _PT_H 1

#include <machine/vm.h>

#include "vm.h"
#include "pagetable.h"

#if defined(__x86_64__)
/*
 * A page table of four levels. VM reads and writes the tables through its
 * direct map (DMAP()), so pt_t has only the root.
 */
typedef struct {
	uint64_t *pt_dir;	/* the PML4, in the direct map */
	phys_bytes pt_dir_phys;	/* physical address of the PML4 */
	int pt_tables;		/* page tables below the PML4 */
} pt_t;
#else
/* A pagetable. */
typedef struct {
	/* Directory entries in VM addr space - root of page table.  */
	u32_t *pt_dir;		/* page aligned (ARCH_VM_DIR_ENTRIES) */
	u32_t pt_dir_phys;	/* physical address of pt_dir */

	/* Pointers to page tables in VM address space. */
	u32_t *pt_pt[ARCH_VM_DIR_ENTRIES];

	/* When looking for a hole in virtual address space, start
	 * looking here. This is in linear addresses, i.e.,
	 * not as the process sees it but the position in the page
	 * page table. This is just a hint.
	 */
	u32_t pt_virtop;
} pt_t;
#endif

/* The number of page tables of a space below its root. */
#if defined(__x86_64__)
#define VM_PT_TABLES(vmp)	((vmp)->vm_pt.pt_tables)
#else
#define VM_PT_TABLES(vmp)	ARCH_VM_DIR_ENTRIES
#endif

#define CLICKSPERPAGE (VM_PAGE_SIZE/CLICK_SIZE)

#endif
