/*
 * The MINIX-CS part of the DRM core: the start of the devices of a DRM
 * driver process (drm_minix_init()).
 *
 * Minors: the minor of a DRM device is its DRM minor (/dev/dri/card0 is 0,
 * /dev/dri/renderD128 is 128). The shim keeps the minors 0 to 255 for the
 * devices drm/0 to drm/255 of the DRM major (register_chrdev()).
 *
 * ABI: some ioctls of the DRM uapi have open(2) flags (DRM_CLOEXEC is
 * O_CLOEXEC). The DRM core compiles with the flags of FreeBSD, and the
 * programs use the flags of MINIX-CS (<sys/fcntl.h>). O_CLOEXEC has
 * another value in FreeBSD; the access modes and O_NONBLOCK have the same
 * values. drm_minix_ioctl_in() changes O_CLOEXEC in these ioctls.
 *
 * PCI information: DRM_IOCTL_GET_PCIINFO of OpenBSD and DragonFly gives
 * the PCI address and the PCI IDs of the device of a DRM file, also on a
 * render node. libdrm uses it for drmGetDevice2(), which Mesa and the X
 * server use to find the driver of a device. The DRM core of drm-kmod
 * does not have the ioctl (FreeBSD gives the data with sysctl), thus
 * drm_minix_ioctl() does it.
 */
#include <linux/types.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/pci.h>
#include <sys/errno.h>
#include <sys/fcntl.h>

#include <drm/drm.h>
#include <drm/drm_device.h>
#include <drm/drm_file.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_mode.h>

#include <fbsdkpi.h>

#include "drmkpi.h"

#define MINIX_O_CLOEXEC	0x00400000	/* O_CLOEXEC of MINIX-CS */

static uint32_t
drm_minix_oflags(uint32_t flags)
{

	if ((flags & MINIX_O_CLOEXEC) != 0)
		flags = (flags & ~MINIX_O_CLOEXEC) | O_CLOEXEC;
	return (flags);
}

static void
drm_minix_ioctl_in(unsigned long cmd, void *data)
{
	struct drm_prime_handle *ph;
	struct drm_mode_create_lease *cl;

	switch (cmd) {
	case DRM_IOCTL_PRIME_HANDLE_TO_FD:
		ph = data;
		ph->flags = drm_minix_oflags(ph->flags);
		break;
	case DRM_IOCTL_MODE_CREATE_LEASE:
		cl = data;
		cl->flags = drm_minix_oflags(cl->flags);
		break;
	}
}

static int
drm_minix_pciinfo(struct linux_file *filp, struct drm_pciinfo *info)
{
	struct drm_file *file_priv;
	struct device *dev;
	struct pci_dev *pdev;

	if (filp->f_op == NULL || filp->f_op->unlocked_ioctl != drm_ioctl)
		return (ENOTTY);
	file_priv = filp->private_data;
	dev = file_priv->minor->dev->dev;
	if (dev == NULL || !dev_is_pci(dev))
		return (ENODEV);
	pdev = to_pci_dev(dev);
	info->domain = pci_domain_nr(pdev->bus);
	info->bus = pdev->bus->number;
	info->dev = PCI_SLOT(pdev->devfn);
	info->func = PCI_FUNC(pdev->devfn);
	info->vendor_id = pdev->vendor;
	info->device_id = pdev->device;
	info->subvendor_id = pdev->subsystem_vendor;
	info->subdevice_id = pdev->subsystem_device;
	info->revision_id = pdev->revision;
	return (0);
}

/* The ioctls of the DRM files (LinuxKPI files) that drm-kmod does not do. */
static int
drm_minix_ioctl(const struct fileops *ops, void *f_data, unsigned long cmd,
    void *data)
{

	if (ops != &linuxfileops)
		return (ENOIOCTL);
	switch (cmd) {
	case DRM_IOCTL_GET_PCIINFO:
		return (drm_minix_pciinfo(f_data, data));
	}
	return (ENOIOCTL);
}

int
drm_minix_init(void)
{
	int error;

	if ((error = fbsdkpi_cdev_fixed_minors("drm/", 256)) != 0)
		return (error);
	fbsdkpi_cdev_ioctl_abi(drm_minix_ioctl_in);
	fbsdkpi_cdev_ioctl_hook(drm_minix_ioctl);
	return (0);
}
