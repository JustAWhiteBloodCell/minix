/*
 * The data of the VM system and the VFS that LinuxKPI refers to. The direct
 * map of the shim does not use dmaplimit (machine/vmparam.h). The kernel
 * VM object has no pages; the vnode operations of notyet.c use the vnode
 * operation descriptions.
 *
 * Each object type has pager methods (pagertab), because LinuxKPI calls
 * them (for example vm_pager_page_unswapped() when a fault handler moves
 * a shmem page to the object of a VMA). The objects of the shim have no
 * backing store: a pager has no pages, and the other methods are empty.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/lock.h>
#include <sys/rwlock.h>
#include <sys/pctrie.h>
#include <sys/vnode.h>

#include <vm/vm.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vm_pager.h>
#include <vm/pmap.h>

struct kva_layout_s kva_layout;
vm_paddr_t dmaplimit;
struct vm_object kernel_object_store;

static boolean_t
nostore_haspage(vm_object_t object __unused, vm_pindex_t pindex __unused,
    int *before, int *after)
{

	if (before != NULL)
		*before = 0;
	if (after != NULL)
		*after = 0;
	return (FALSE);
}

static const struct pagerops nostore_pager_ops = {
	.pgo_haspage = nostore_haspage,
};

const struct pagerops *pagertab[16] = {
	[OBJT_SWAP] = &nostore_pager_ops,
	[OBJT_VNODE] = &nostore_pager_ops,
	[OBJT_DEVICE] = &nostore_pager_ops,
	[OBJT_PHYS] = &nostore_pager_ops,
	[OBJT_DEAD] = &nostore_pager_ops,
	[OBJT_SG] = &nostore_pager_ops,
	[OBJT_MGTDEVICE] = &nostore_pager_ops,
};

struct vnodeop_desc vop_stat_desc = {
	.vdesc_name = __DECONST(char *, "vop_stat")
};
struct vnodeop_desc vop_unlock_desc = {
	.vdesc_name = __DECONST(char *, "vop_unlock")
};
