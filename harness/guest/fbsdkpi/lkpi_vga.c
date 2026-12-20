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

#define VGA_VENDOR	0x1234
#define VGA_DEVICE	0x1111

#define VGA_MMIO_BAR	2
#define VBE_ID		0x500	/* the VBE ID register in the MMIO BAR */
#define VBE_ID_MASK	0xfff0
#define VBE_ID_BASE	0xb0c0

/* The results for lkpi_vga_main.c. */
int	lkpi_vga_failures;
int	lkpi_vga_probed;
int	lkpi_vga_removed;

#define FAIL(...) do {							\
	printf("FAIL: " __VA_ARGS__);					\
	lkpi_vga_failures++;						\
} while (0)

static void __iomem *vga_mmio;

static int
vga_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct sysinfo si;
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
