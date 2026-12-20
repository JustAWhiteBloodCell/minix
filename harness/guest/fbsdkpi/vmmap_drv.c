/*
 * A FreeBSD driver for the test of mmap(2) of a device of the FreeBSD
 * driver shim (docs/device-model.md, L5). It attaches to the edu device of
 * QEMU and makes the device "fbvmmap". mmap(2) of the device gives
 * (vmmap_test.h):
 *   - VMT_OBJECT: an OBJT_PHYS VM object with pages of the shim. The
 *     driver writes and reads them through the direct map (PHYS_TO_DMAP).
 *   - VMT_PAGER: a device pager (cdev_pager_allocate(9)) whose fault
 *     function gives the registers of edu (fictitious pages).
 *   - VMT_DMMAP: d_mmap_single() gives ENODEV, thus d_mmap() gives the
 *     physical address of the registers.
 * The ioctl VMT_MAPFIND maps the object into the process with
 * vm_map_find(9), as the GEM mmap ioctl of i915 does.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/conf.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mman.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/pctrie.h>
#include <sys/proc.h>
#include <sys/rman.h>
#include <sys/rwlock.h>

#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/pmap.h>
#include <vm/vm_map.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vm_pager.h>

#include <machine/bus.h>
#include <machine/resource.h>

#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include "vmmap_test.h"

#define	EDU_VENDOR	0x1234
#define	EDU_DEVICE	0x11e8

struct cdev	*vmt_dev;
int		 vmt_attached;
static vm_paddr_t vmt_bar;
static struct resource *vmt_mem;
static int vmt_mem_rid;
static struct mtx vmt_mtx;
MTX_SYSINIT(vmt_mtx, &vmt_mtx, "vmt", MTX_DEF);
static vm_object_t vmt_object;
static int vmt_pager_handle;

static void
vmt_write(vm_page_t m, const char *text)
{

	strlcpy((char *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(m)), text, 64);
}

/* A new object of VMT_NPAGES pages with 'text' and the page number. */
static vm_object_t
vmt_object_new(const char *text)
{
	vm_object_t obj;
	vm_page_t m;
	char buf[64];
	int i;

	obj = vm_pager_allocate(OBJT_PHYS, NULL, VMT_NPAGES * PAGE_SIZE,
	    VM_PROT_ALL, 0, NULL);
	if (obj == NULL)
		return (NULL);
	VM_OBJECT_WLOCK(obj);
	for (i = 0; i < VMT_NPAGES; i++) {
		m = vm_page_grab(obj, i, VM_ALLOC_NORMAL | VM_ALLOC_ZERO |
		    VM_ALLOC_NOBUSY);
		if (m == NULL)
			break;
		snprintf(buf, sizeof(buf), "%s %d", text, i);
		vmt_write(m, buf);
	}
	VM_OBJECT_WUNLOCK(obj);
	return (obj);
}

static int
vmt_pager_ctor(void *handle __unused, vm_ooffset_t size __unused,
    vm_prot_t prot __unused, vm_ooffset_t foff __unused,
    struct ucred *cred __unused, u_short *color)
{

	*color = 0;
	return (0);
}

static void
vmt_pager_dtor(void *handle __unused)
{
}

/* The pages of the device pager are the registers of edu. */
static int
vmt_pager_fault(vm_object_t object, vm_ooffset_t offset, int prot __unused,
    vm_page_t *mres)
{
	vm_paddr_t pa = vmt_bar + (offset - VMT_PAGER);
	vm_page_t page;

	if (offset < VMT_PAGER || offset >= VMT_PAGER + PAGE_SIZE)
		return (VM_PAGER_FAIL);
	if (((*mres)->flags & PG_FICTITIOUS) != 0) {
		page = *mres;
		vm_page_updatefake(page, pa, VM_MEMATTR_UNCACHEABLE);
	} else {
		page = vm_page_getfake(pa, VM_MEMATTR_UNCACHEABLE);
		vm_page_replace(page, object, (*mres)->pindex, *mres);
		*mres = page;
	}
	vm_page_valid(page);
	return (VM_PAGER_OK);
}

static const struct cdev_pager_ops vmt_pager_ops = {
	.cdev_pg_ctor	= vmt_pager_ctor,
	.cdev_pg_dtor	= vmt_pager_dtor,
	.cdev_pg_fault	= vmt_pager_fault,
};

static int
vmt_mmap_single(struct cdev *dev __unused, vm_ooffset_t *offset,
    vm_size_t size, struct vm_object **objp, int nprot)
{
	vm_object_t obj;

	if (*offset == VMT_OBJECT) {
		if (size > VMT_NPAGES * PAGE_SIZE)
			return (EINVAL);
		mtx_lock(&vmt_mtx);
		obj = vmt_object;
		vm_object_reference(obj);
		mtx_unlock(&vmt_mtx);
		*objp = obj;
		return (0);
	}
	if (*offset == VMT_PAGER) {
		if (size > PAGE_SIZE)
			return (EINVAL);
		*objp = cdev_pager_allocate(&vmt_pager_handle, OBJT_DEVICE,
		    &vmt_pager_ops, size, nprot, *offset, NULL);
		return (*objp == NULL ? EINVAL : 0);
	}
	return (ENODEV);
}

static int
vmt_mmap(struct cdev *dev __unused, vm_ooffset_t offset, vm_paddr_t *paddr,
    int nprot __unused, vm_memattr_t *memattr)
{

	if (offset < VMT_DMMAP || offset >= VMT_DMMAP + PAGE_SIZE)
		return (EINVAL);
	*paddr = vmt_bar + (offset - VMT_DMMAP);
	*memattr = VM_MEMATTR_UNCACHEABLE;
	return (0);
}

static int
vmt_release(struct vmt_release *r)
{
	vm_paddr_t pa[VMT_NPAGES];
	vm_page_t m[VMT_NPAGES];
	vm_object_t obj;
	int i;

	mtx_lock(&vmt_mtx);
	obj = vmt_object;
	vmt_object = NULL;
	mtx_unlock(&vmt_mtx);
	VM_OBJECT_RLOCK(obj);
	for (i = 0; i < VMT_NPAGES; i++) {
		m[i] = vm_page_lookup(obj, i);
		pa[i] = VM_PAGE_TO_PHYS(m[i]);
	}
	VM_OBJECT_RUNLOCK(obj);
	/*
	 * The mapping of the process keeps a reference of the object, as a
	 * map entry of FreeBSD does. Thus the driver removes the pages from
	 * the object: they are free. Then it drops its reference.
	 */
	VM_OBJECT_WLOCK(obj);
	vm_object_page_remove(obj, 0, 0, 0);
	VM_OBJECT_WUNLOCK(obj);
	vm_object_deallocate(obj);
	r->renewed = r->reused = 0;
	for (i = 0; i < VMT_NPAGES; i++) {
		if (VM_PAGE_TO_PHYS(m[i]) != pa[i])
			r->renewed++;
		vmt_write(m[i], "new owner");
		r->reused++;
	}
	if ((obj = vmt_object_new("second object")) == NULL)
		return (ENOMEM);
	mtx_lock(&vmt_mtx);
	vmt_object = obj;
	mtx_unlock(&vmt_mtx);
	return (0);
}

/* Four contiguous pages below 4 GB, aligned to 16 KiB. */
static int
vmt_contig(void)
{
	vm_page_t m;
	int i;

	m = vm_page_alloc_noobj_contig(VM_ALLOC_WIRED | VM_ALLOC_ZERO, 4, 0,
	    0xffffffffUL, 4 * PAGE_SIZE, 0, VM_MEMATTR_DEFAULT);
	if (m == NULL)
		return (1);
	if ((VM_PAGE_TO_PHYS(m) & (4 * PAGE_SIZE - 1)) != 0 ||
	    VM_PAGE_TO_PHYS(&m[3]) + PAGE_SIZE > 0x100000000ULL)
		return (2);
	for (i = 1; i < 4; i++) {
		if (VM_PAGE_TO_PHYS(&m[i]) !=
		    VM_PAGE_TO_PHYS(m) + i * PAGE_SIZE)
			return (3);
		if (PHYS_TO_DMAP(VM_PAGE_TO_PHYS(&m[i])) !=
		    PHYS_TO_DMAP(VM_PAGE_TO_PHYS(m)) + i * PAGE_SIZE)
			return (4);
		if (PHYS_TO_VM_PAGE(VM_PAGE_TO_PHYS(&m[i]) + 8) != &m[i])
			return (5);
		if (DMAP_TO_PHYS(PHYS_TO_DMAP(VM_PAGE_TO_PHYS(&m[i]))) !=
		    VM_PAGE_TO_PHYS(&m[i]))
			return (6);
	}
	for (i = 0; i < 4; i++)
		if (vm_page_unwire_noq(&m[i]))
			vm_page_free(&m[i]);
	return (0);
}

/* Map the object into the process of the ioctl, as i915_gem_mmap_ioctl(). */
static void
vmt_mapfind(struct vmt_mapfind *mf, struct thread *td)
{
	vm_map_t map = &td->td_proc->p_vmspace->vm_map;
	vm_offset_t addr = 0;
	vm_object_t obj;
	int rv;

	mtx_lock(&vmt_mtx);
	obj = vmt_object;
	vm_object_reference(obj);
	mtx_unlock(&vmt_mtx);
	rv = vm_map_find(map, obj, 0, &addr, VMT_NPAGES * PAGE_SIZE, 0,
	    VMFS_OPTIMAL_SPACE, VM_PROT_READ | VM_PROT_WRITE,
	    VM_PROT_READ | VM_PROT_WRITE, MAP_INHERIT_SHARE);
	if (rv != KERN_SUCCESS)
		vm_object_deallocate(obj);
	mf->error = rv == KERN_SUCCESS ? 0 : vm_mmap_to_errno(rv);
	mf->addr = addr;
}

static int
vmt_ioctl(struct cdev *dev __unused, u_long cmd, caddr_t data,
    int fflag __unused, struct thread *td)
{
	struct vmt_text *t;
	vm_page_t m;
	int i;

	switch (cmd) {
	case VMT_READ:
		t = (struct vmt_text *)data;
		mtx_lock(&vmt_mtx);
		VM_OBJECT_RLOCK(vmt_object);
		for (i = 0; i < VMT_NPAGES; i++) {
			m = vm_page_lookup(vmt_object, i);
			strlcpy(t->text[i],
			    (char *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(m)),
			    sizeof(t->text[i]));
		}
		VM_OBJECT_RUNLOCK(vmt_object);
		mtx_unlock(&vmt_mtx);
		return (0);
	case VMT_RELEASE:
		return (vmt_release((struct vmt_release *)data));
	case VMT_CONTIG:
		*(int *)data = vmt_contig();
		return (0);
	case VMT_MAPFIND:
		vmt_mapfind((struct vmt_mapfind *)data, td);
		return (0);
	}
	return (ENOTTY);
}

static struct cdevsw vmt_cdevsw = {
	.d_version	= D_VERSION,
	.d_name		= "fbvmmap",
	.d_ioctl	= vmt_ioctl,
	.d_mmap		= vmt_mmap,
	.d_mmap_single	= vmt_mmap_single,
};

static int
vmt_probe(device_t dev)
{

	if (pci_get_vendor(dev) != EDU_VENDOR ||
	    pci_get_device(dev) != EDU_DEVICE)
		return (ENXIO);
	device_set_desc(dev, "QEMU edu device for mmap");
	return (BUS_PROBE_DEFAULT);
}

static int
vmt_attach(device_t dev)
{

	vmt_mem_rid = PCIR_BAR(0);
	vmt_mem = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &vmt_mem_rid,
	    RF_ACTIVE);
	if (vmt_mem == NULL)
		return (ENXIO);
	vmt_bar = rman_get_start(vmt_mem);
	if ((vmt_object = vmt_object_new("page of the object")) == NULL)
		return (ENOMEM);
	vmt_dev = make_dev(&vmt_cdevsw, 0, UID_ROOT, GID_WHEEL, 0666,
	    "fbvmmap");
	vmt_attached = 1;
	return (0);
}

static device_method_t vmt_methods[] = {
	DEVMETHOD(device_probe,		vmt_probe),
	DEVMETHOD(device_attach,	vmt_attach),
	DEVMETHOD_END
};

static driver_t vmt_driver = {
	.name = "vmt",
	.methods = vmt_methods,
	.size = 0,
};

DRIVER_MODULE(vmt, pci, vmt_driver, NULL, NULL);
