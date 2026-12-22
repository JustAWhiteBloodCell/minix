
#ifndef _VMPROC_H 
#define _VMPROC_H 1

#include <minix/bitmap.h>
#include <machine/archtypes.h>

#include "pt.h"
#include "vm.h"
#include "regionavl.h"

struct vmproc;

struct vmproc {
	int		vm_flags;
	endpoint_t	vm_endpoint;
	pt_t		vm_pt;	/* page table data */
	struct boot_image *vm_boot; /* if boot time process */

	/* Regions in virtual address space. */
	region_avl vm_regions_avl;
	vir_bytes  vm_region_top;	/* highest vaddr last inserted */
	int vm_acl;
	int vm_slot;		/* process table slot */
	int vm_leader;		/* VMF_THREAD: slot that owns the address space */
	int vm_threads;		/* number of VMF_THREAD slots that use this one */
	volatile int vm_busy;	/* lock of the space (vm_space_trylock()) */
#if VMSTATS
	int vm_bytecopies;
#endif
	vir_bytes	vm_total;
	vir_bytes	vm_total_max;
	u64_t		vm_minor_page_fault;
	u64_t		vm_major_page_fault;
};

/* Bits for vm_flags */
#define VMF_INUSE	0x001	/* slot contains a process */
#define VMF_EXITING	0x002	/* PM is cleaning up this process */
#define VMF_VM_INSTANCE 0x010   /* This is a VM process instance */
#define VMF_THREAD	0x020	/* slot uses the address space of vm_leader */
#define VMF_INHIBITED	0x040	/* VM stopped the process (VMINHIBIT), or
				 * the process waits for VM (VMF_NOSTOP) */
#define VMF_NOSTOP	0x080	/* VMF_INHIBITED with no stop: the process
				 * waits for VM (VMCTL_VMINHIBIT_TRY) */

/* A user process has the call mask of all user processes (see acl.c). */
#define VM_USER_ACL	0
#define vm_is_user(vmp)	(vm_space(vmp)->vm_acl == VM_USER_ACL)

#endif
