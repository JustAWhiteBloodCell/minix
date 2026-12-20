/*
 * The vgapci bus: the driver of FreeBSD for display devices
 * (dev/pci/vga_pci.c). It attaches to each PCI device of the display
 * class, and gives the PCI interfaces of the device to its children.
 * LinuxKPI registers a DRM driver (the PCI driver name "drmn", for example
 * i915) with the devclass "vgapci": the DRM driver attaches to the vgapci
 * device, not to the PCI device.
 *
 * The shim has no kernel linker: a library member that has only a
 * DRIVER_MODULE() is not in the program. pci.c refers to
 * fbsdkpi_vgapci_driver, thus each program with the PCI bus has vgapci.
 *
 * The shim has no BIOS emulator: x86bios_get_orm() gives NULL, thus
 * vga_pci_repost() fails and the option ROM of the boot display is not
 * run again.
 */
#include <dev/pci/vga_pci.c>

driver_t *fbsdkpi_vgapci_driver = &vga_pci_driver;

/* The BIOS emulator of FreeBSD (compat/x86bios). The shim has none. */
void *
x86bios_get_orm(uint32_t offset __unused)
{

	return (NULL);
}

void
x86bios_init_regs(struct x86regs *regs)
{

	memset(regs, 0, sizeof(*regs));
}

void x86bios_call(struct x86regs *, uint16_t, uint16_t) __dead2;

void
x86bios_call(struct x86regs *regs __unused, uint16_t seg __unused,
    uint16_t off __unused)
{

	panic("x86bios_call: the shim has no BIOS emulator");
}

uint32_t
x86bios_get_intr(int intno __unused)
{

	return (0);
}
