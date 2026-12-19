/*
 * The interfaces of the VM system, the VFS and the file descriptors that
 * libfbsdkpi does not give yet (docs/device-model.md). LinuxKPI refers to
 * them, thus a LinuxKPI program links. A call stops the process with a
 * panic that names the function.
 *
 * The file does not include the FreeBSD headers that declare these
 * functions: each function has the same form here.
 */
#include <sys/param.h>
#include <sys/systm.h>

#define	NOTYET(f)							\
	void f(void) __dead2;						\
	void								\
	f(void)								\
	{								\
		panic("%s: not in libfbsdkpi", #f);			\
	}

NOTYET(PHYS_TO_VM_PAGE)
NOTYET(VOP_STAT_APV)
NOTYET(VOP_UNLOCK_APV)
NOTYET(_fdrop)
NOTYET(_vn_lock)
NOTYET(backlight_destroy)
NOTYET(backlight_register)
NOTYET(cdev_mgtdev_pager_free_pages)
NOTYET(cdev_pager_allocate)
NOTYET(cdev_pager_lookup)
NOTYET(fgetown)
NOTYET(finit)
NOTYET(firmware_get_flags)
NOTYET(firmware_put)
NOTYET(fsetown)
NOTYET(funsetown)
NOTYET(invfo_chmod)
NOTYET(invfo_chown)
NOTYET(invfo_sendfile)
NOTYET(invfo_truncate)
NOTYET(knlist_add)
NOTYET(knlist_init)
NOTYET(knlist_remove)
NOTYET(knote)
NOTYET(knote_triv_copy)
NOTYET(kva_alloc)
NOTYET(kva_free)
NOTYET(pci_reserve_map)
NOTYET(pmap_extract_and_hold)
NOTYET(pmap_invalidate_cache)
NOTYET(pmap_mapdev_attr)
NOTYET(pmap_page_is_mapped)
NOTYET(pmap_page_set_memattr)
NOTYET(pmap_qenter)
NOTYET(pmap_qremove)
NOTYET(pmap_remove_all)
NOTYET(pmap_unmapdev)
NOTYET(seldrain)
NOTYET(selrecord)
NOTYET(selwakeup)
NOTYET(vm_fault_quick_hold_pages)
NOTYET(vm_free_count)
NOTYET(vm_map_range_valid_KBI)
NOTYET(vm_mmap_object)
NOTYET(vm_object_deallocate)
NOTYET(vm_object_set_memattr)
NOTYET(vm_page_alloc_noobj)
NOTYET(vm_page_alloc_noobj_contig)
NOTYET(vm_page_alloc_noobj_contig_domain)
NOTYET(vm_page_busy_acquire)
NOTYET(vm_page_dirty_KBI)
NOTYET(vm_page_free)
NOTYET(vm_page_getfake)
NOTYET(vm_page_grab_iter)
NOTYET(vm_page_initfake)
NOTYET(vm_page_iter_init)
NOTYET(vm_page_iter_insert)
NOTYET(vm_page_iter_limit_init)
NOTYET(vm_page_reclaim_contig)
NOTYET(vm_page_remove)
NOTYET(vm_page_replace)
NOTYET(vm_page_unwire)
NOTYET(vm_page_unwire_noq)
NOTYET(vm_page_updatefake)
NOTYET(vm_page_valid)
NOTYET(vm_page_xunbusy_hard)
NOTYET(vm_pager_allocate)
NOTYET(vm_wait)
NOTYET(vn_fill_kinfo_vnode)
NOTYET(vref)
NOTYET(vrele)
