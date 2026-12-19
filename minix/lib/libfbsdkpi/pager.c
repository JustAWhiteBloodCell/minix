/*
 * vm_pager_allocate(9) and the scatter/gather pager (OBJT_SG). The other
 * pagers are in vmpage.c. This file is apart from vmpage.c because the
 * scatter/gather lists (subr_sglist.c) use the functions of bus_dma and of
 * the PCI bus, which only system services have.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/lock.h>
#include <sys/pctrie.h>
#include <sys/rwlock.h>
#include <sys/sglist.h>

#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vm_pager.h>

#include "shim.h"

static void
sg_pager_dealloc(vm_object_t object)
{

	sglist_free(object->handle);
}

/*
 * The scatter/gather pager: the pages of the object are the pages of the
 * list 'sg', which must be page-aligned. The object holds the list.
 */
static vm_object_t
sg_pager_allocate(struct sglist *sg, vm_ooffset_t size, vm_ooffset_t off)
{
	vm_object_t object;
	vm_pindex_t npages = 0;
	int i;

	if ((off & PAGE_MASK) != 0)
		return (NULL);
	for (i = 0; i < sg->sg_nseg; i++) {
		if ((sg->sg_segs[i].ss_paddr & PAGE_MASK) != 0 ||
		    (sg->sg_segs[i].ss_len & PAGE_MASK) != 0)
			return (NULL);
		npages += sg->sg_segs[i].ss_len / PAGE_SIZE;
	}
	if (OFF_TO_IDX(off) + OFF_TO_IDX(round_page(size)) > npages)
		return (NULL);
	fbsdkpi_sg_pager_dealloc = sg_pager_dealloc;
	object = vm_object_allocate(OBJT_SG, npages);
	object->handle = sglist_hold(sg);
	return (object);
}

vm_object_t
vm_pager_allocate(objtype_t type, void *handle, vm_ooffset_t size,
    vm_prot_t prot, vm_ooffset_t off, struct ucred *cred)
{

	switch (type) {
	case OBJT_DEVICE:
		return (cdev_pager_allocate(handle, OBJT_DEVICE,
		    &fbsdkpi_old_dev_pager_ops, size, prot, off, cred));
	case OBJT_PHYS:
	case OBJT_SWAP:
		return (vm_object_allocate(type,
		    OFF_TO_IDX(round_page(off + size))));
	case OBJT_SG:
		return (sg_pager_allocate(handle, size, off));
	default:
		return (NULL);
	}
}
