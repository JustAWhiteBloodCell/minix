/*
 * Open the DRM devices of the i915 service on a node with no Intel GPU.
 * The DRM core has the device drm/0 (minor 0), but no GPU has it: the open
 * must fail with ENODEV (drm_minor_acquire()), and not wait. No GPU
 * registered a DRM minor, thus the alias dri/card0 does not exist.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int
main(void)
{
	int fd, r = 0;

	alarm(10);
	if ((fd = open("/dev/drm/0", O_RDWR)) >= 0) {
		printf("FAIL: open of /dev/drm/0 with no GPU succeeds\n");
		r = 1;
	} else if (errno != ENODEV && errno != ENXIO) {
		printf("FAIL: open of /dev/drm/0: %s\n", strerror(errno));
		r = 1;
	}
	if (access("/dev/dri/card0", F_OK) == 0) {
		printf("FAIL: /dev/dri/card0 exists with no GPU\n");
		r = 1;
	}
	return r;
}
