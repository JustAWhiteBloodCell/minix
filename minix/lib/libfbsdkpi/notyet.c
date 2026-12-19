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

NOTYET(VOP_STAT_APV)
NOTYET(VOP_UNLOCK_APV)
NOTYET(_falloc_noinstall)
NOTYET(_vn_lock)
NOTYET(backlight_destroy)
NOTYET(backlight_register)
NOTYET(cdev_mgtdev_pager_free_pages)
NOTYET(eventfd_get)
NOTYET(eventfd_put)
NOTYET(eventfd_signal)
NOTYET(falloc_caps)
NOTYET(fdclose)
NOTYET(fget)
NOTYET(fget_unlocked)
NOTYET(fgetown)
NOTYET(finstall)
NOTYET(firmware_get_flags)
NOTYET(firmware_put)
NOTYET(fsetown)
NOTYET(invfo_chmod)
NOTYET(invfo_chown)
NOTYET(invfo_kqfilter)
NOTYET(invfo_rdwr)
NOTYET(invfo_sendfile)
NOTYET(invfo_truncate)
NOTYET(knlist_add)
NOTYET(knlist_remove)
NOTYET(knote_triv_copy)
NOTYET(kva_alloc)
NOTYET(kva_free)
NOTYET(pmap_extract_and_hold)
NOTYET(pmap_invalidate_cache)
NOTYET(pmap_mapdev_attr)
NOTYET(pmap_qenter)
NOTYET(pmap_qremove)
NOTYET(pmap_remove_all)
NOTYET(pmap_unmapdev)
NOTYET(vm_fault_quick_hold_pages)
NOTYET(vm_free_count)
NOTYET(vm_map_range_valid_KBI)
NOTYET(vn_fill_kinfo_vnode)
