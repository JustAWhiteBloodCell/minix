/*
 * A system service that runs the DRM driver drmtest_drv.c on the DRM core
 * of drm-kmod (libdrmkpi), LinuxKPI and the FreeBSD driver shim. drmtest.sh
 * starts it with RS for the device node of the major of the service. The
 * service writes "minor N" (the minor of dri/card0) to the file that its
 * first argument gives, or a "FAIL:" line.
 */
#include <minix/drivers.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <fbsdkpi/fbsdkpi.h>
#include <fbsdkpi/drm-kmod/drmkpi.h>

extern struct drm_device *dt_drm;
extern int dt_failures, dt_probed;

int
main(int argc, char **argv)
{
	const char *n;
	char name[16];
	int fd, m, minor, r;

	sef_startup();
	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_APPEND)) < 0)
		return 1;
	/* The messages of the shim go to stderr. */
	dup2(fd, STDERR_FILENO);
	setvbuf(stderr, NULL, _IONBF, 0);

	/* The SYSINITs of module_init() start the DRM core and register the
	 * driver.
	 */
	/* The minors and the ioctl ABI of the DRM devices. */
	if ((r = drm_minix_init()) != 0) {
		fprintf(stderr, "FAIL: drm_minix_init gives %d\n", r);
		return 1;
	}
	fbsdkpi_init();
	if ((r = fbsdkpi_pci_init()) != 0) {
		fprintf(stderr, "FAIL: fbsdkpi_pci_init gives %d\n", r);
		return 1;
	}
	if (dt_probed != 1 || dt_failures != 0 || dt_drm == NULL) {
		fprintf(stderr, "FAIL: the probe ran %d times, %d failures\n",
		    dt_probed, dt_failures);
		return 1;
	}
	for (m = 0; m <= 128; m += 128) {
		snprintf(name, sizeof(name), "drm/%d", m);
		n = fbsdkpi_cdev_minor_name(m);
		if (n == NULL || strcmp(n, name) != 0) {
			fprintf(stderr, "FAIL: minor %d is %s, not %s\n", m,
			    n != NULL ? n : "no device", name);
			return 1;
		}
	}
	if ((minor = fbsdkpi_cdev_name_minor("dri/card0")) < 0) {
		fprintf(stderr, "FAIL: no device dri/card0\n");
		return 1;
	}
	fprintf(stderr, "minor %d\n", minor);
	fbsdkpi_cdev_task();
}
