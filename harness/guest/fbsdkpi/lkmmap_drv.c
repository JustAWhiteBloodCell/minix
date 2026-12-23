/*
 * A Linux driver with mmap(2), on LinuxKPI and the FreeBSD driver shim,
 * for lkmmap_test.c. lkmmap_main.c runs it in a system service. The
 * driver is a PCI driver for the edu device of QEMU with a misc device.
 * The offset of mmap(2) selects the memory (lkmmap_test.h):
 *
 *   LKM_RAM: two pages of alloc_page() through a fault handler that uses
 *     vmf_insert_pfn() (LinuxKPI: an OBJT_MGTDEVICE object with
 *     cdev_pg_populate).
 *   LKM_BAR: BAR 0 through a fault handler. The driver registers the BAR
 *     as fictitious pages (vm_phys_fictitious_reg_range()), as the DRM
 *     drivers of FreeBSD do for an aperture.
 *   LKM_REMAP: BAR 0 with io_remap_pfn_range() in the mmap function
 *     (LinuxKPI: an OBJT_SG object).
 *   LKM_CACHE_WB, LKM_CACHE_WC, LKM_CACHE_UC: a RAM buffer for each cache
 *     mode, through a fault handler. The mmap function sets the cache mode
 *     in vm_page_prot (pgprot_writecombine(), pgprot_noncached()), as a GPU
 *     driver does for a buffer that the GPU reads.
 *
 * The driver is also a PCI driver for the ivshmem device of QEMU, whose
 * BAR 2 is RAM of the host. The ioctl LKM_IOTIME measures writes through
 * ioremap() and ioremap_wc() of that BAR (pmap_mapdev_attr() of the shim).
 *
 * read(2) gives the first bytes of the first RAM page, thus the test sees
 * the writes of the process through the driver. The ioctl LKM_ADD adds
 * 1000 to an int with copy_from_user() and copy_to_user(). The ioctl
 * LKM_SWAP swaps the two RAM pages and calls unmap_mapping_range(): the
 * next access of the process goes to the fault handler again.
 *
 * LinuxKPI selects how it gives the ioctl data to the driver from the
 * system call vector of the process (SV_PROC_ABI()): the probe checks that
 * the process of the shim has one.
 *
 * The program is Linux kernel code. Compile it with LINUXKPI_CC
 * (harness/mxh/suites.py).
 */
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/shmem_fs.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include <sys/proc.h>
#include <sys/sysent.h>

#include <vm/vm.h>
#include <vm/vm_object.h>
#include <vm/vm_pager.h>
#include <vm/vm_phys.h>

#include "lkmmap_test.h"

#define EDU_VENDOR	0x1234
#define EDU_DEVICE	0x11e8
#define IVSHMEM_VENDOR	0x1af4
#define IVSHMEM_DEVICE	0x1110

int		lkm_failures;
int		lkm_probed;
void		*lkm_cdev;	/* the struct cdev of FreeBSD */

static struct page *lkm_pages[LKM_NPAGES];
static resource_size_t lkm_bar, lkm_bar_len;
/* The handles of the mappings: one VM object for each kind. */
static int lkm_ram_handle, lkm_bar_handle;

/* The RAM buffers of the cache modes: write-back, write-combining and
 * uncached. Each buffer has its own handle, thus its own VM object.
 */
#define LKM_CACHE_MODES	3
static struct page *lkm_cache_pages[LKM_CACHE_MODES][LKM_CACHE_NPAGES];
static int lkm_cache_handle[LKM_CACHE_MODES];

/* BAR 2 of the ivshmem device: RAM of the host. */
static resource_size_t lkm_shm, lkm_shm_len;

#define FAIL(...) do {						\
	printf("FAIL: " __VA_ARGS__);				\
	lkm_failures++;						\
} while (0)

static void
lkm_vm_open(struct vm_area_struct *vma)
{
}

static void
lkm_vm_close(struct vm_area_struct *vma)
{
}

/* Insert the page of 'pfn' at the fault address. */
static int
lkm_insert(struct vm_fault *vmf, unsigned long pfn)
{
	struct vm_area_struct *vma = vmf->vma;
	vm_fault_t ret;

	VM_OBJECT_WLOCK(vma->vm_obj);
	ret = lkpi_vmf_insert_pfn_prot_locked(vma, vmf->address, pfn,
	    vma->vm_page_prot);
	VM_OBJECT_WUNLOCK(vma->vm_obj);
	return (ret);
}

static int
lkm_ram_fault(struct vm_fault *vmf)
{
	unsigned long i = (vmf->address - vmf->vma->vm_start) >> PAGE_SHIFT;

	if (i >= LKM_NPAGES)
		return (VM_FAULT_SIGBUS);
	return (lkm_insert(vmf, page_to_pfn(lkm_pages[i])));
}

static int
lkm_bar_fault(struct vm_fault *vmf)
{
	unsigned long i = (vmf->address - vmf->vma->vm_start) >> PAGE_SHIFT;

	if (i >= lkm_bar_len >> PAGE_SHIFT)
		return (VM_FAULT_SIGBUS);
	return (lkm_insert(vmf, (lkm_bar >> PAGE_SHIFT) + i));
}

static int
lkm_cache_fault(struct vm_fault *vmf)
{
	struct vm_area_struct *vma = vmf->vma;
	unsigned long i = (vmf->address - vma->vm_start) >> PAGE_SHIFT;
	int mode = (int *)vma->vm_private_data - lkm_cache_handle;

	if (i >= LKM_CACHE_NPAGES)
		return (VM_FAULT_SIGBUS);
	return (lkm_insert(vmf, page_to_pfn(lkm_cache_pages[mode][i])));
}

static const struct vm_operations_struct lkm_cache_ops = {
	.open = lkm_vm_open,
	.close = lkm_vm_close,
	.fault = lkm_cache_fault,
};

static const struct vm_operations_struct lkm_ram_ops = {
	.open = lkm_vm_open,
	.close = lkm_vm_close,
	.fault = lkm_ram_fault,
};

static const struct vm_operations_struct lkm_bar_ops = {
	.open = lkm_vm_open,
	.close = lkm_vm_close,
	.fault = lkm_bar_fault,
};

static int
lkm_mmap(struct file *filp, struct vm_area_struct *vma)
{
	unsigned long len = vma->vm_end - vma->vm_start;
	int mode;

	switch (vma->vm_pgoff << PAGE_SHIFT) {
	case LKM_RAM:
		if (len > LKM_NPAGES * PAGE_SIZE)
			return (-EINVAL);
		vma->vm_ops = &lkm_ram_ops;
		vma->vm_private_data = &lkm_ram_handle;
		return (0);
	case LKM_BAR:
		if (len > lkm_bar_len)
			return (-EINVAL);
		vma->vm_ops = &lkm_bar_ops;
		vma->vm_private_data = &lkm_bar_handle;
		return (0);
	case LKM_REMAP:
		if (len > lkm_bar_len)
			return (-EINVAL);
		return (io_remap_pfn_range(vma, vma->vm_start,
		    lkm_bar >> PAGE_SHIFT, len,
		    pgprot_noncached(vma->vm_page_prot)));
	case LKM_CACHE_WB:
	case LKM_CACHE_WC:
	case LKM_CACHE_UC:
		if (len > LKM_CACHE_NPAGES * PAGE_SIZE)
			return (-EINVAL);
		mode = ((vma->vm_pgoff << PAGE_SHIFT) - LKM_CACHE_WB) /
		    (LKM_CACHE_WC - LKM_CACHE_WB);
		if (mode == 1)
			vma->vm_page_prot =
			    pgprot_writecombine(vma->vm_page_prot);
		else if (mode == 2)
			vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);
		vma->vm_ops = &lkm_cache_ops;
		vma->vm_private_data = &lkm_cache_handle[mode];
		return (0);
	default:
		return (-EINVAL);
	}
}

static ssize_t
lkm_read(struct file *filp, char __user *buf, size_t len, loff_t *off)
{

	if (len > 64)
		len = 64;
	if (copy_to_user(buf, page_address(lkm_pages[0]), len) != 0)
		return (-EFAULT);
	return (len);
}

/* The shortest time of 5 runs to write all words of 'p' 4 times. */
static unsigned long long
lkm_write_time(volatile uint64_t *p)
{
	unsigned long long best = ~0ULL, t;
	size_t i, n = LKM_IOTIME_LEN / sizeof(*p);
	int run, k;

	for (run = 0; run < 5; run++) {
		t = ktime_get_ns();
		for (k = 0; k < 4; k++)
			for (i = 0; i < n; i++)
				p[i] = i + k;
		t = ktime_get_ns() - t;
		if (t < best)
			best = t;
	}
	return (best);
}

static int
lkm_iotime(struct lkm_iotime *r)
{
	void *uc, *wc;

	memset(r, 0, sizeof(*r));
	if (lkm_shm_len < LKM_IOTIME_LEN) {
		r->error = ENXIO;
		return (0);
	}
	uc = ioremap(lkm_shm, LKM_IOTIME_LEN);
	wc = ioremap_wc(lkm_shm, LKM_IOTIME_LEN);
	if (uc == NULL || wc == NULL)
		r->error = ENOMEM;
	else {
		r->uc_write = lkm_write_time(uc);
		r->wc_write = lkm_write_time(wc);
	}
	if (uc != NULL)
		iounmap(uc);
	if (wc != NULL)
		iounmap(wc);
	return (0);
}

static long
lkm_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct lkm_iotime t;
	int v;

	if (cmd == LKM_IOTIME) {
		lkm_iotime(&t);
		if (copy_to_user((void __user *)arg, &t, sizeof(t)) != 0)
			return (-EFAULT);
		return (0);
	}

	if (cmd == LKM_SWAP) {
		struct page *page = lkm_pages[0];

		lkm_pages[0] = lkm_pages[1];
		lkm_pages[1] = page;
		unmap_mapping_range(&lkm_ram_handle, 0, 0, 1);
		return (0);
	}
	if (cmd != LKM_ADD)
		return (-ENOTTY);
	if (copy_from_user(&v, (void __user *)arg, sizeof(v)) != 0)
		return (-EFAULT);
	v += 1000;
	if (copy_to_user((void __user *)arg, &v, sizeof(v)) != 0)
		return (-EFAULT);
	return (0);
}

static int
lkm_open(struct inode *inode, struct file *filp)
{

	return (0);
}

static int
lkm_release(struct inode *inode, struct file *filp)
{

	return (0);
}

static const struct file_operations lkm_fops = {
	.owner = THIS_MODULE,
	.open = lkm_open,
	.release = lkm_release,
	.read = lkm_read,
	.unlocked_ioctl = lkm_ioctl,
	.mmap = lkm_mmap,
};

static struct miscdevice lkm_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "lkmmap",
	.fops = &lkm_fops,
};

static void *lkm_freebsd_cdev(struct linux_cdev *);

/*
 * The shmem file of LinuxKPI (shmem_file_setup(), shmem_read_mapping_page())
 * gives each page of the file one page, also when the driver reads it
 * again. The GEM objects of the DRM drivers keep their data there. When
 * a fault handler inserts a shmem page in the object of a VMA
 * (vmf_insert_pfn()), LinuxKPI calls the pager methods of the shmem object
 * (vm_pager_page_unswapped()): each object type has pager methods.
 */
#define LKM_SHMEM_NPAGES	20

/*
 * Ranges of fictitious pages that contain other ranges. The fbdev
 * emulation of i915 registers its frame buffer, which is in the GTT
 * aperture, and then the i915 service registers all of the aperture. The
 * shim gave EBUSY for the aperture, and the i915 service stopped. Check
 * both sequences: a range around a registered range, and a range in a
 * registered range. An address must always have the page of the first
 * registered range that contains it. Ranges that overlap but do not
 * contain each other give EBUSY. At the end, no range is registered.
 */
static int
lkm_check_nested(void)
{
	vm_paddr_t sub = lkm_bar + PAGE_SIZE;
	vm_page_t m, outer;
	int error;

	if ((error = vm_phys_fictitious_reg_range(sub, sub + PAGE_SIZE,
	    VM_MEMATTR_UNCACHEABLE)) != 0) {
		FAIL("the range of one page gives %d\n", error);
		return (-error);
	}
	m = PHYS_TO_VM_PAGE(sub);
	if ((error = vm_phys_fictitious_reg_range(lkm_bar,
	    lkm_bar + lkm_bar_len, VM_MEMATTR_UNCACHEABLE)) != 0) {
		FAIL("a range around a registered range gives %d\n", error);
		return (-error);
	}
	if (m == NULL || PHYS_TO_VM_PAGE(sub) != m ||
	    VM_PAGE_TO_PHYS(m) != sub) {
		FAIL("the page of the first range changed\n");
		return (-EINVAL);
	}
	if ((error = vm_phys_fictitious_reg_range(lkm_bar + lkm_bar_len -
	    PAGE_SIZE, lkm_bar + lkm_bar_len + PAGE_SIZE,
	    VM_MEMATTR_UNCACHEABLE)) != EBUSY) {
		FAIL("a range that overlaps the end of a range gives %d, "
		    "not EBUSY\n", error);
		return (-EINVAL);
	}
	vm_phys_fictitious_unreg_range(sub, sub + PAGE_SIZE);
	if ((outer = PHYS_TO_VM_PAGE(sub)) == NULL ||
	    VM_PAGE_TO_PHYS(outer) != sub) {
		FAIL("no page of the outer range after the unregister\n");
		return (-EINVAL);
	}
	if ((error = vm_phys_fictitious_reg_range(sub, sub + PAGE_SIZE,
	    VM_MEMATTR_UNCACHEABLE)) != 0) {
		FAIL("a range in a registered range gives %d\n", error);
		return (-error);
	}
	if (PHYS_TO_VM_PAGE(sub) != outer) {
		FAIL("a range in a registered range changed the page\n");
		return (-EINVAL);
	}
	vm_phys_fictitious_unreg_range(sub, sub + PAGE_SIZE);
	vm_phys_fictitious_unreg_range(lkm_bar, lkm_bar + lkm_bar_len);
	if (PHYS_TO_VM_PAGE(sub) != NULL) {
		FAIL("a page after the unregister of all ranges\n");
		return (-EINVAL);
	}
	return (0);
}

static int
lkm_check_shmem(void)
{
	struct page *pages[LKM_SHMEM_NPAGES], *p;
	struct file *filp;
	int i, n;

	filp = shmem_file_setup("lkmmap", LKM_SHMEM_NPAGES * PAGE_SIZE,
	    VM_NORESERVE);
	if (IS_ERR(filp)) {
		FAIL("shmem_file_setup gives %ld\n", PTR_ERR(filp));
		return (-ENOMEM);
	}
	for (n = 0; n < LKM_SHMEM_NPAGES; n++) {
		pages[n] = shmem_read_mapping_page(filp->f_shmem, n);
		if (IS_ERR(pages[n])) {
			FAIL("shmem_read_mapping_page of page %d gives %ld\n",
			    n, PTR_ERR(pages[n]));
			break;
		}
		*(int *)page_address(pages[n]) = n + 1;
	}
	for (i = OBJT_SWAP; i < OBJT_FIRST_DYN; i++)
		if (pagertab[i] == NULL)
			FAIL("object type %d has no pager methods\n", i);
	if (n > 0 && pagertab[OBJT_SWAP] != NULL) {
		VM_OBJECT_WLOCK(filp->f_shmem);
		vm_pager_page_unswapped(pages[0]);
		VM_OBJECT_WUNLOCK(filp->f_shmem);
	}
	for (i = 0; i < n; i++) {
		p = shmem_read_mapping_page(filp->f_shmem, i);
		if (p != pages[i] || *(int *)page_address(p) != i + 1)
			FAIL("shmem page %d: a different page or data\n", i);
		if (!IS_ERR(p))
			put_page(p);
		put_page(pages[i]);
	}
	fput(filp);
	return (n == LKM_SHMEM_NPAGES ? 0 : -ENOMEM);
}

static int
lkm_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	int error, i;

	if (pdev->vendor == IVSHMEM_VENDOR) {
		if ((error = pci_enable_device(pdev)) != 0) {
			FAIL("pci_enable_device of ivshmem gives %d\n", error);
			return (error);
		}
		lkm_shm = pci_resource_start(pdev, 2);
		lkm_shm_len = pci_resource_len(pdev, 2);
		return (0);
	}
	lkm_probed++;
	if (curthread->td_proc->p_sysent == NULL ||
	    SV_PROC_ABI(curthread->td_proc) != SV_ABI_FREEBSD) {
		FAIL("the process of the shim has no system call vector of "
		    "the FreeBSD ABI\n");
		return (-ENXIO);
	}
	if ((error = lkm_check_shmem()) != 0)
		return (error);
	if ((error = pci_enable_device(pdev)) != 0 ||
	    (error = pci_request_regions(pdev, "lkmmap")) != 0) {
		FAIL("cannot enable the device: %d\n", error);
		return (error);
	}
	lkm_bar = pci_resource_start(pdev, 0);
	lkm_bar_len = pci_resource_len(pdev, 0);
	if (lkm_bar == 0 || lkm_bar_len < 2 * PAGE_SIZE) {
		FAIL("BAR 0 at %#jx, %ju bytes\n", (uintmax_t)lkm_bar,
		    (uintmax_t)lkm_bar_len);
		return (-ENXIO);
	}
	if ((error = lkm_check_nested()) != 0)
		return (error);
	if ((error = vm_phys_fictitious_reg_range(lkm_bar,
	    lkm_bar + lkm_bar_len, VM_MEMATTR_UNCACHEABLE)) != 0) {
		FAIL("vm_phys_fictitious_reg_range gives %d\n", error);
		return (-error);
	}
	for (i = 0; i < LKM_NPAGES; i++) {
		if ((lkm_pages[i] = alloc_page(GFP_KERNEL | __GFP_ZERO)) ==
		    NULL) {
			FAIL("alloc_page fails\n");
			return (-ENOMEM);
		}
		snprintf(page_address(lkm_pages[i]), PAGE_SIZE,
		    "lkpi page %d", i);
	}
	for (i = 0; i < LKM_CACHE_MODES * LKM_CACHE_NPAGES; i++) {
		struct page **pp = &lkm_cache_pages[i / LKM_CACHE_NPAGES]
		    [i % LKM_CACHE_NPAGES];

		if ((*pp = alloc_page(GFP_KERNEL | __GFP_ZERO)) == NULL) {
			FAIL("alloc_page fails\n");
			return (-ENOMEM);
		}
	}
	if ((error = misc_register(&lkm_misc)) != 0) {
		FAIL("misc_register gives %d\n", error);
		return (error);
	}
	lkm_cdev = lkm_freebsd_cdev(lkm_misc.cdev);
	return (0);
}

static void
lkm_remove(struct pci_dev *pdev)
{
}

static const struct pci_device_id lkm_ids[] = {
	{ PCI_DEVICE(EDU_VENDOR, EDU_DEVICE) },
	{ PCI_DEVICE(IVSHMEM_VENDOR, IVSHMEM_DEVICE) },
	{ 0 }
};

static struct pci_driver lkm_driver = {
	.name = "lkmmap",
	.id_table = lkm_ids,
	.probe = lkm_probe,
	.remove = lkm_remove,
};

static int __init
lkm_init(void)
{

	return (pci_register_driver(&lkm_driver));
}
module_init(lkm_init);

/*
 * The FreeBSD device of a Linux character device, for the minor of the
 * service. LinuxKPI defines "cdev" as "linux_cdev" for Linux code.
 */
#undef cdev
static void *
lkm_freebsd_cdev(struct linux_cdev *ldev)
{

	return (ldev->cdev);
}
