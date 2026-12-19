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
#include <unistd.h>

#include <fbsdkpi/fbsdkpi.h>

extern struct drm_device *dt_drm;
extern int dt_failures, dt_probed;

int
main(int argc, char **argv)
{
	int fd, minor, r;

	sef_startup();
	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_APPEND)) < 0)
		return 1;
	/* The messages of the shim go to stderr. */
	dup2(fd, STDERR_FILENO);
	setvbuf(stderr, NULL, _IONBF, 0);

	/* The SYSINITs of module_init() start the DRM core and register the
	 * driver.
	 */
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
	if ((minor = fbsdkpi_cdev_name_minor("dri/card0")) < 0) {
		fprintf(stderr, "FAIL: no device dri/card0\n");
		return 1;
	}
	fprintf(stderr, "minor %d\n", minor);
	fbsdkpi_cdev_task();
}
