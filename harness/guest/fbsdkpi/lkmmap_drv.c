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
 *
 * read(2) gives the first bytes of the first RAM page, thus the test sees
 * the writes of the process through the driver.
 *
 * The program is Linux kernel code. Compile it with LINUXKPI_CC
 * (harness/mxh/suites.py).
 */
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include <vm/vm.h>
#include <vm/vm_phys.h>

#include "lkmmap_test.h"

#define EDU_VENDOR	0x1234
#define EDU_DEVICE	0x11e8

int		lkm_failures;
int		lkm_probed;
void		*lkm_cdev;	/* the struct cdev of FreeBSD */

static struct page *lkm_pages[LKM_NPAGES];
static resource_size_t lkm_bar, lkm_bar_len;
/* The handles of the mappings: one VM object for each kind. */
static int lkm_ram_handle, lkm_bar_handle;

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
	.mmap = lkm_mmap,
};

static struct miscdevice lkm_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "lkmmap",
	.fops = &lkm_fops,
};

static void *lkm_freebsd_cdev(struct linux_cdev *);

static int
lkm_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	int error, i;

	lkm_probed++;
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
