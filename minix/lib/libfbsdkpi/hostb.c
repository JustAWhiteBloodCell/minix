/*
 * The host bridge driver of FreeBSD (dev/pci/hostb_pci.c). It attaches to
 * each PCI device of the class host bridge (6/0). LinuxKPI names a struct
 * pci_dev with the name of its device (lkpinew_pci_dev()), and a device
 * with no driver has no name: the host bridge that i915 finds (0:0.0,
 * intel_gmch_bridge_setup()) must have a driver.
 *
 * The shim has no kernel linker: a library member that has only a
 * DRIVER_MODULE() is not in the program. pci.c refers to
 * fbsdkpi_hostb_driver, thus each program with the PCI bus has hostb.
 */
#include <dev/pci/hostb_pci.c>

driver_t *fbsdkpi_hostb_driver = &pci_hostb_driver;
