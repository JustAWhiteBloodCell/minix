/*
 * A system service that runs the FreeBSD character driver cdev_drv.c with
 * the character driver of the FreeBSD driver shim (fbsdkpi_cdev_task()).
 * cdev.sh starts it with RS for the device node of the major of the
 * service. The service writes "minor N" (the minor of the device) to the
 * file that its first argument gives, or a "FAIL:" line. It also checks
 * that the shim has more than 256 devices, the list of the devices of the
 * cdevsw, and the minor of an alias.
 */
#include <minix/drivers.h>
#include <sys/lwpctl.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include <fbsdkpi/fbsdkpi.h>

#include "cdev_test.h"

extern struct cdev *fbt_dev;

int fbt_cpu(void);

/* The CPU of the calling thread, or -1. */
int
fbt_cpu(void)
{
	static __thread struct lwpctl *lc;

	if (lc == NULL && _lwp_ctl(LWPCTL_FEATURE_CURCPU, &lc) != 0)
		return -1;
	return (int)lc->lc_curcpu;
}
extern int fbt_alias, fbt_listed, fbt_listed_dev, fbt_many;

int
main(int argc, char **argv)
{
	int fd, minor;

	sef_startup();
	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_APPEND)) < 0)
		return 1;
	/* The messages of the shim go to stderr. */
	dup2(fd, STDERR_FILENO);
	setvbuf(stderr, NULL, _IONBF, 0);

	fbsdkpi_init();
	if (fbt_many != FBT_MANY || fbt_dev == NULL) {
		fprintf(stderr, "FAIL: make_dev made %d of %d devices, then "
		    "fbtest %s\n", fbt_many, FBT_MANY,
		    fbt_dev == NULL ? "failed" : "");
		return 1;
	}
	if (fbt_listed != FBT_MANY + 1 || !fbt_listed_dev)
		fprintf(stderr, "FAIL: the cdevsw lists %d devices, not %d; "
		    "fbtest is %sin the list\n", fbt_listed, FBT_MANY + 1,
		    fbt_listed_dev ? "" : "not ");
	minor = fbsdkpi_cdev_name_minor("fbtest-alias");
	if (!fbt_alias || minor < 0 || minor == fbsdkpi_cdev_minor(fbt_dev) ||
	    fbsdkpi_cdev_name_minor("fbtest") != fbsdkpi_cdev_minor(fbt_dev))
		fprintf(stderr, "FAIL: the alias of fbtest: %d, minor %d\n",
		    fbt_alias, minor);
	fprintf(stderr, "minor %d\n", fbsdkpi_cdev_minor(fbt_dev));
	fbsdkpi_cdev_task();
}
