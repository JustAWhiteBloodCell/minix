/*
 * Open /dev/dri/card0 of the i915 service on a node with no Intel GPU. The
 * DRM core has the device of minor 0, but no GPU has it: the open must fail
 * with ENODEV (drm_minor_acquire()), and not wait.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int
main(void)
{
	int fd;

	alarm(10);
	if ((fd = open("/dev/dri/card0", O_RDWR)) >= 0) {
		printf("FAIL: open of /dev/dri/card0 with no GPU succeeds\n");
		return 1;
	}
	if (errno != ENODEV && errno != ENXIO) {
		printf("FAIL: open of /dev/dri/card0: %s\n", strerror(errno));
		return 1;
	}
	return 0;
}
