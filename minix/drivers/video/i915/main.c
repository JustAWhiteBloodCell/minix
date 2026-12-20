/*
 * The Intel graphics driver process: the i915 driver of drm-kmod
 * (libi915kpi) on the DRM core (libdrmkpi), LinuxKPI and the FreeBSD driver
 * shim. The device files are those of the DRM core, with the major number
 * DRM_MAJOR: the minor of a device is its DRM minor (/dev/dri/card0 is 0,
 * /dev/dri/renderD128 is 128), with the fixed minors of the shim
 * (drm_minix_init()).
 */
#include <minix/drivers.h>

#include <fbsdkpi/fbsdkpi.h>
#include <fbsdkpi/drm-kmod/drmkpi.h>
#include <fbsdkpi/drm-kmod/i915kpi.h>

int
main(void)
{
	int r;

	sef_startup();
	fbsdkpi_log_kernel();

	if ((r = drm_minix_init()) != 0)
		panic("i915: drm_minix_init gives %d", r);

	/* i915_init() reads the stolen memory that the quirks find. */
	fbsdkpi_pci_early();

	/* The SYSINITs of module_init() start the DRM core and register
	 * i915. The PCI bus of the shim then attaches the GPUs that the PCI
	 * server gives to the process.
	 */
	fbsdkpi_init();
	if ((r = fbsdkpi_pci_init()) != 0)
		panic("i915: the PCI bus of the shim gives %d", r);
	if ((r = i915_minix_aperture()) != 0)
		panic("i915: the GTT aperture gives %d", r);
	fbsdkpi_cdev_task();
	return 0;
}
