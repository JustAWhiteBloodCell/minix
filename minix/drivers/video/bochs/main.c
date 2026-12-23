/*
 * The KMS driver process for the Bochs display of QEMU: bochs_drv.c
 * (libbochskpi) on the DRM core (libdrmkpi), LinuxKPI and the FreeBSD
 * driver shim. The device files are those of the DRM core, with the major
 * number DRM_MAJOR (drm_minix_init()).
 */
#include <minix/drivers.h>

#include <fbsdkpi/fbsdkpi.h>
#include <fbsdkpi/drm-kmod/drmkpi.h>

int
main(void)
{
	int r;

	sef_startup();
	fbsdkpi_log_kernel();

	if ((r = drm_minix_init()) != 0)
		panic("bochs: drm_minix_init gives %d", r);

	/* The SYSINIT of module_init() registers the driver. The PCI bus of
	 * the shim then attaches the devices that the PCI server gives to the
	 * process.
	 */
	fbsdkpi_init();
	if ((r = fbsdkpi_pci_init()) != 0)
		panic("bochs: the PCI bus of the shim gives %d", r);
	fbsdkpi_cdev_task();
	return 0;
}
