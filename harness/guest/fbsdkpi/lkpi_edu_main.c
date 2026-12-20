/*
 * A system service that runs the Linux driver lkpi_edu.c on LinuxKPI and
 * the PCI bus of the FreeBSD driver shim. edu.sh starts it with RS on a
 * node that has the edu device of QEMU.
 *
 * The service writes the messages of the driver and a "FAIL:" line for
 * each failure to the file that its first argument gives, then "done".
 * Then it waits until RS stops it. With the second argument "msi", the
 * driver keeps MSI enabled to its end (lkpi_edu_keep_msi).
 */
#include <minix/drivers.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <fbsdkpi/fbsdkpi.h>

extern int lkpi_edu_failures, lkpi_edu_probed, lkpi_edu_removed;
extern int lkpi_edu_interrupts, lkpi_edu_keep_msi;
void lkpi_edu_exit(void);

static int
sef_cb_init(int type, sef_init_info_t *info)
{

	return OK;
}

int
main(int argc, char **argv)
{
	message m;
	int fd, r, status;

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();
	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_TRUNC)) < 0)
		return 1;
	if (argc > 2 && strcmp(argv[2], "msi") == 0)
		lkpi_edu_keep_msi = 1;
	/* The messages of the shim go to stderr. */
	dup2(fd, STDERR_FILENO);
	setvbuf(stderr, NULL, _IONBF, 0);

	/* The SYSINIT of module_init() registers the Linux driver. */
	fbsdkpi_init();
	if ((r = fbsdkpi_pci_init()) != 0) {
		fprintf(stderr, "FAIL: fbsdkpi_pci_init gives %d\n", r);
		lkpi_edu_failures++;
	}
	if (lkpi_edu_probed != 1) {
		fprintf(stderr, "FAIL: the probe of the Linux driver ran %d "
		    "times, not 1\n", lkpi_edu_probed);
		lkpi_edu_failures++;
	}
	lkpi_edu_exit();
	if (lkpi_edu_probed == 1 && lkpi_edu_removed != 1) {
		fprintf(stderr, "FAIL: the remove of the Linux driver ran %d "
		    "times, not 1\n", lkpi_edu_removed);
		lkpi_edu_failures++;
	}

	fprintf(stderr, "%d interrupts, %d failures\ndone\n",
	    lkpi_edu_interrupts, lkpi_edu_failures);

	for (;;)
		sef_receive_status(ANY, &m, &status);
}
