/*
 * drmnames: libdrm finds the device name of the other node type of a DRM
 * device: drmGetRenderDeviceNameFromFd() of /dev/dri/card0 gives
 * /dev/dri/renderD128.
 *
 * Root cause: on systems other than Linux and FreeBSD, libdrm made the
 * name of the other node type from the minor number of the open node,
 * without the change to the base minor of the other type: card0 gave
 * renderD0. The X server (glamor) opens that name for each DRI3 client,
 * thus DRI3Open failed with BadAlloc and the GL clients used softpipe.
 */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <xf86drm.h>

int
main(void)
{
	int fd, failures = 0;
	char *name;

	if ((fd = open("/dev/dri/card0", O_RDWR)) < 0) {
		perror("FAIL: open /dev/dri/card0");
		return 1;
	}
	name = drmGetRenderDeviceNameFromFd(fd);
	if (name == NULL || strcmp(name, "/dev/dri/renderD128") != 0) {
		printf("FAIL: the render node of card0 is /dev/dri/renderD128, "
		    "not %s\n", name ? name : "(none)");
		failures++;
	}
	name = drmGetPrimaryDeviceNameFromFd(fd);
	if (name == NULL || strcmp(name, "/dev/dri/card0") != 0) {
		printf("FAIL: the primary node of card0 is /dev/dri/card0, "
		    "not %s\n", name ? name : "(none)");
		failures++;
	}
	if (failures == 0)
		printf("drmnames: all checks pass\n");
	return failures != 0;
}
