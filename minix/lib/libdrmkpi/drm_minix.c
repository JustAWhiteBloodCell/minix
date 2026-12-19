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
 */
#include <linux/types.h>
#include <sys/fcntl.h>

#include <drm/drm.h>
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

int
drm_minix_init(void)
{
	int error;

	if ((error = fbsdkpi_cdev_fixed_minors("drm/", 256)) != 0)
		return (error);
	fbsdkpi_cdev_ioctl_abi(drm_minix_ioctl_in);
	return (0);
}
