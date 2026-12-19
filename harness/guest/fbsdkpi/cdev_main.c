/*
 * A system service that runs the FreeBSD character driver cdev_drv.c with
 * the character driver of the FreeBSD driver shim (fbsdkpi_cdev_task()).
 * cdev.sh starts it with RS for the device node of the major of the
 * service. The service writes "minor N" (the minor of the device) to the
 * file that its first argument gives, or a "FAIL:" line.
 */
#include <minix/drivers.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include <fbsdkpi/fbsdkpi.h>

extern struct cdev *fbt_dev;

int
main(int argc, char **argv)
{
	int fd;

	sef_startup();
	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_APPEND)) < 0)
		return 1;
	/* The messages of the shim go to stderr. */
	dup2(fd, STDERR_FILENO);
	setvbuf(stderr, NULL, _IONBF, 0);

	fbsdkpi_init();
	if (fbt_dev == NULL) {
		fprintf(stderr, "FAIL: make_dev failed\n");
		return 1;
	}
	fprintf(stderr, "minor %d\n", fbsdkpi_cdev_minor(fbt_dev));
	fbsdkpi_cdev_task();
}
