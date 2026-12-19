/*
 * A system service that runs the FreeBSD driver vmmap_drv.c with the PCI
 * bus and the character driver of the FreeBSD driver shim. vmmap.sh starts
 * it with RS for the device node of the major of the service. The service
 * writes "minor N" (the minor of the device) to the file that its first
 * argument gives, or a "FAIL:" line.
 */
#include <minix/drivers.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include <fbsdkpi/fbsdkpi.h>

extern struct cdev *vmt_dev;
extern int vmt_attached;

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

	fbsdkpi_init();
	if ((r = fbsdkpi_pci_init()) != 0) {
		fprintf(stderr, "FAIL: fbsdkpi_pci_init gives %d\n", r);
		return 1;
	}
	if (!vmt_attached || vmt_dev == NULL) {
		fprintf(stderr, "FAIL: the driver is not attached\n");
		return 1;
	}
	fprintf(stderr, "minor %d\n", fbsdkpi_cdev_minor(vmt_dev));
	fbsdkpi_cdev_task();
}
