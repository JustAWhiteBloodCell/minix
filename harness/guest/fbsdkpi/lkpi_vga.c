/*
 * A Linux DRM PCI driver for the display device 1234:1111 of QEMU (the
 * bochs VGA device), on LinuxKPI (liblinuxkpi) and the PCI bus of the
 * FreeBSD driver shim (libfbsdkpi). lkpi_vga_main.c runs it in a system
 * service.
 *
 * LinuxKPI registers a PCI driver with the name "drmn" (a DRM driver of
 * drm-kmod, for example i915) with the devclass "vgapci", not "pci". On
 * FreeBSD, the vgapci driver (dev/pci/vga_pci.c) attaches to each display
 * device, and the DRM driver attaches to the vgapci device. The shim had
 * no vgapci driver: the probe of a DRM driver did not run, and i915 did
 * not attach to the GPU of a real computer.
 *
 * The driver checks that its probe runs one time, that its parent is a
 * vgapci device, and that the PCI interfaces work through vgapci: the
 * configuration space, pci_enable_device(), pci_request_regions() (the
 * resource list of the PCI device) and pci_iomap() of the register BAR
 * (the VBE ID register of the bochs device).
 *
 * The driver also finds the host bridge 0:0.0, as i915 does
 * (intel_gmch_bridge_setup()). The service may use the bridge (class 6/0
 * in lkpi_vga.conf), the shim does not reserve it, and the driver hostb
 * attaches to it: LinuxKPI names the struct pci_dev with the name of the
 * device, and a device with no driver has no name (a NULL pointer in
 * vsnprintf()). i915.conf did not give the bridge: on a NUC, i915 stopped
 * with "bridge device not found".
 *
 * The driver finds the ISA bridge with pci_get_class(), as
 * intel_detect_pch() of i915 does to find the PCH. No FreeBSD driver
 * attaches to the bridge, thus LinuxKPI gives a NULL format to
 * vsnprintf() for the name of its kobject. vsnprintf() of the shim must
 * accept it, as kvprintf(9) of FreeBSD does: vsnprintf(3) of libc read
 * the NULL format, and i915 stopped on a NUC. The service may use the
 * bridge (class 6/1 in lkpi_vga.conf), and both QEMU machines have one
 * (PIIX3 and ICH9). i915.conf did not give the ISA bridge: i915 found no
 * PCH and read a NULL table of hot plug pins.
 *
 * The driver maps two pages with vmap() and the register BAR with
 * vmap_pfn(), as i915 does for the pages of a GEM object
 * (i915_gem_object_pin_map()). vmap() uses kva_alloc(9) and pmap_qenter(9)
 * of the shim: the shim did not have them, and i915 stopped on a NUC with
 * "panic: kva_alloc: not in libfbsdkpi".
 *
 * The driver reads and writes the VGA MSR register (I/O ports 0x3cc and
 * 0x3c2) with inb() and outb(), as intel_vga_reset_io_mem() of i915 does.
 * The port instructions need the I/O privilege of the process
 * (IOPENABLE in lkpi_vga.conf, sys_enable_iop() in the shim). Without it
 * the instruction stopped i915 with a general protection fault on a NUC.
 *
 * It also checks si_meminfo(), which i915 calls when it attaches: the
 * free RAM (vm_free_count()) is more than 0 and not more than all RAM. The
 * shim did not give vm_free_count(): the call stopped i915 on a NUC with
 * a panic.
 *
 * The program is Linux kernel code. Compile it with LINUXKPI_CC
 * (harness/mxh/suites.py).
 */
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/vmalloc.h>

#define VGA_VENDOR	0x1234
#define VGA_DEVICE	0x1111

#define VGA_MMIO_BAR	2
#define VBE_ID		0x500	/* the VBE ID register in the MMIO BAR */
#define VBE_ID_MASK	0xfff0
#define VBE_ID_BASE	0xb0c0

#define VGA_MSR_READ	0x3cc	/* the I/O ports of the VGA MSR register */
#define VGA_MSR_WRITE	0x3c2

#define HOST_BRIDGE_CLASS	0x0600	/* the base class and subclass */

/* The results for lkpi_vga_main.c. */
int	lkpi_vga_failures;
int	lkpi_vga_probed;
int	lkpi_vga_removed;

#define FAIL(...) do {							\
	printf("FAIL: " __VA_ARGS__);					\
	lkpi_vga_failures++;						\
} while (0)

static void __iomem *vga_mmio;

#define VMAP_MARK	0x5a5a0000u

/* vmap() of two pages and vmap_pfn() of the register BAR. */
static void
check_vmap(struct pci_dev *pdev)
{
	struct page *pages[2];
	unsigned long pfn;
	uint32_t *va, *p;
	void *bar;
	int i;

	for (i = 0; i < 2; i++)
		pages[i] = alloc_page(GFP_KERNEL | __GFP_ZERO);
	if (pages[0] == NULL || pages[1] == NULL) {
		FAIL("alloc_page: NULL\n");
		goto out;
	}
	for (i = 0; i < 2; i++)
		*(uint32_t *)page_address(pages[i]) = VMAP_MARK + i;
	va = vmap(pages, 2, VM_MAP, PAGE_KERNEL);
	if (va == NULL) {
		FAIL("vmap of 2 pages: NULL\n");
		goto out;
	}
	for (i = 0; i < 2; i++) {
		p = (uint32_t *)((char *)va + i * PAGE_SIZE);
		if (*p != VMAP_MARK + i)
			FAIL("vmap: page %d has 0x%08x, not 0x%08x\n", i, *p,
			    VMAP_MARK + i);
		p[1] = VMAP_MARK + 0x10 + i;
		if (((uint32_t *)page_address(pages[i]))[1] !=
		    VMAP_MARK + 0x10 + i)
			FAIL("vmap: a write does not go to page %d\n", i);
	}
	vunmap(va);

	pfn = pci_resource_start(pdev, VGA_MMIO_BAR) >> PAGE_SHIFT;
	bar = vmap_pfn(&pfn, 1, pgprot_noncached(PAGE_KERNEL));
	if (bar == NULL)
		FAIL("vmap_pfn of the register BAR: NULL\n");
	else {
		if ((readw((char *)bar + VBE_ID) & VBE_ID_MASK) != VBE_ID_BASE)
			FAIL("vmap_pfn: VBE ID register 0x%04x\n",
			    readw((char *)bar + VBE_ID));
		vunmap(bar);
	}
out:
	for (i = 0; i < 2; i++)
		if (pages[i] != NULL)
			__free_page(pages[i]);
}

static int
vga_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct pci_dev *bridge, *isa;
	struct sysinfo si;
	u16 bridge_class;
	u8 msr;
	device_t parent;
	u16 vendor;
	u16 vbe_id;
	int error;

	lkpi_vga_probed++;
	if (pdev->vendor != VGA_VENDOR || pdev->device != VGA_DEVICE)
		FAIL("probe of device %04x:%04x\n", pdev->vendor,
		    pdev->device);
	parent = device_get_parent(pdev->dev.bsddev);
	if (parent == NULL ||
	    strcmp(device_get_name(parent), "vgapci") != 0)
		FAIL("the parent of the DRM device is %s, not vgapci\n",
		    parent != NULL ? device_get_nameunit(parent) : "NULL");
	if (pci_read_config_word(pdev, PCI_VENDOR_ID, &vendor) != 0 ||
	    vendor != VGA_VENDOR)
		FAIL("configuration space: vendor 0x%04x\n", vendor);

	bridge = pci_get_domain_bus_and_slot(pci_domain_nr(pdev->bus), 0,
	    PCI_DEVFN(0, 0));
	if (bridge == NULL)
		FAIL("the host bridge 0:0.0 is not on the PCI bus\n");
	else {
		/* LinuxKPI gives only the base class in bridge->class. */
		if (pci_read_config_word(bridge, PCIR_SUBCLASS,
		    &bridge_class) != 0)
			bridge_class = 0;
		if (bridge->vendor != PCI_VENDOR_ID_INTEL ||
		    bridge_class != HOST_BRIDGE_CLASS)
			FAIL("the host bridge is %04x:%04x, class %04x\n",
			    bridge->vendor, bridge->device, bridge_class);
		pci_dev_put(bridge);
	}
	isa = pci_get_class(PCI_CLASS_BRIDGE_ISA << 8, NULL);
	if (isa == NULL)
		FAIL("pci_get_class: no ISA bridge\n");
	else {
		if (isa->vendor != PCI_VENDOR_ID_INTEL)
			FAIL("the ISA bridge is %04x:%04x\n", isa->vendor,
			    isa->device);
		pci_dev_put(isa);
	}

	msr = inb(VGA_MSR_READ);
	if (msr == 0xff)
		FAIL("the VGA MSR register reads 0xff\n");
	outb(msr, VGA_MSR_WRITE);

	si_meminfo(&si);
	if (si.freeram == 0 || si.freeram > si.totalram ||
	    si.mem_unit != PAGE_SIZE)
		FAIL("si_meminfo: %lu of %lu pages free, page size %u\n",
		    (unsigned long)si.freeram, (unsigned long)si.totalram,
		    (unsigned)si.mem_unit);

	if ((error = pci_enable_device(pdev)) != 0) {
		FAIL("pci_enable_device: %d\n", error);
		return (error);
	}
	if ((error = pci_request_regions(pdev, "lkpi_vga")) != 0) {
		FAIL("pci_request_regions: %d\n", error);
		pci_disable_device(pdev);
		return (error);
	}
	if (pci_resource_len(pdev, VGA_MMIO_BAR) < 0x1000)
		FAIL("BAR %d: length %lu\n", VGA_MMIO_BAR,
		    (unsigned long)pci_resource_len(pdev, VGA_MMIO_BAR));
	vga_mmio = pci_iomap(pdev, VGA_MMIO_BAR, 0);
	if (vga_mmio == NULL)
		FAIL("pci_iomap: NULL\n");
	else {
		vbe_id = readw((char __iomem *)vga_mmio + VBE_ID);
		if ((vbe_id & VBE_ID_MASK) != VBE_ID_BASE)
			FAIL("VBE ID register 0x%04x\n", vbe_id);
	}
	check_vmap(pdev);
	return (0);
}

static void
vga_remove(struct pci_dev *pdev)
{

	lkpi_vga_removed++;
	if (vga_mmio != NULL)
		pci_iounmap(pdev, vga_mmio);
	pci_release_regions(pdev);
	pci_disable_device(pdev);
}

static const struct pci_device_id vga_ids[] = {
	{ PCI_DEVICE(VGA_VENDOR, VGA_DEVICE) },
	{ 0 }
};

/* LinuxKPI takes a driver with the name "drmn" as a DRM driver. */
static struct pci_driver vga_driver = {
	.name = "drmn",
	.id_table = vga_ids,
	.probe = vga_probe,
	.remove = vga_remove,
};

static int __init
vga_init(void)
{
	int error;

	error = pci_register_driver(&vga_driver);
	if (error != 0)
		FAIL("pci_register_driver: %d\n", error);
	return (error);
}
module_init(vga_init);

/* Unregister the driver: the remove of the device runs. */
void lkpi_vga_exit(void);

void
lkpi_vga_exit(void)
{

	pci_unregister_driver(&vga_driver);
}
