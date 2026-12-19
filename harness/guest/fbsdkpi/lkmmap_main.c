/*
 * A system service that runs the Linux driver lkmmap_drv.c on LinuxKPI,
 * with the PCI bus and the character driver of the FreeBSD driver shim.
 * lkmmap.sh starts it with RS for the device node of the major of the
 * service. The service writes "minor N" (the minor of the misc device) to
 * the file that its first argument gives, or a "FAIL:" line.
 */
#include <minix/drivers.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include <fbsdkpi/fbsdkpi.h>

extern struct cdev *lkm_cdev;
extern int lkm_failures, lkm_probed;

int
main(int argc, char **argv)
{
	int fd, r;

	sef_startup();
	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_APPEND)) < 0)
		return 1;
	/* The messages of the shim go to stderr. */
	dup2(fd, STDERR_FILENO);
	setvbuf(stderr, NULL, _IONBF, 0);

	/* The SYSINIT of module_init() registers the Linux driver. */
	fbsdkpi_init();
	if ((r = fbsdkpi_pci_init()) != 0) {
		fprintf(stderr, "FAIL: fbsdkpi_pci_init gives %d\n", r);
		return 1;
	}
	if (lkm_probed != 1 || lkm_failures != 0 || lkm_cdev == NULL) {
		fprintf(stderr, "FAIL: the probe ran %d times, %d failures\n",
		    lkm_probed, lkm_failures);
		return 1;
	}
	fprintf(stderr, "minor %d\n", fbsdkpi_cdev_minor(lkm_cdev));
	fbsdkpi_cdev_task();
}
