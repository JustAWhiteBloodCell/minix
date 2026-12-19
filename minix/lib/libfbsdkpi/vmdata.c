/*
 * The data of the VM system and the VFS that LinuxKPI refers to. The direct
 * map of the shim does not use dmaplimit (machine/vmparam.h). The kernel
 * VM object has no pages; the vnode operations of notyet.c use the vnode
 * operation descriptions.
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
const struct pagerops *pagertab[16];

struct vnodeop_desc vop_stat_desc = {
	.vdesc_name = __DECONST(char *, "vop_stat")
};
struct vnodeop_desc vop_unlock_desc = {
	.vdesc_name = __DECONST(char *, "vop_unlock")
};
