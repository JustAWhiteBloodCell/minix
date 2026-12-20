/*
 * A system service that runs the Linux DRM PCI driver lkpi_vga.c on
 * LinuxKPI and the PCI bus of the FreeBSD driver shim. edu.sh starts it
 * with RS on a node that has the display device 1234:1111 of QEMU.
 *
 * The service writes the messages of the driver and a "FAIL:" line for
 * each failure to the file that its first argument gives, then "done".
 * Then it waits until RS stops it.
 *
 * Before fbsdkpi_init(), the service reads the configuration registers of
 * the display device by its address (pci_cfgregread()), as the early PCI
 * quirks do (fbsdkpi_pci_early()). i915_init() (module_init()) reads the
 * stolen memory that the quirks find. The quirks ran when the PCI bus of
 * the shim attached, after module_init(), and pci_cfgregread() found
 * only the devices of that bus: i915 got no stolen memory on a NUC.
 */
#include <minix/drivers.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include <fbsdkpi/fbsdkpi.h>

/* The early configuration access of x86 (the shim, pci.c). */
uint32_t pci_cfgregread(int domain, int bus, int slot, int func, int reg,
    int bytes);

extern int lkpi_vga_failures, lkpi_vga_probed, lkpi_vga_removed;
void lkpi_vga_exit(void);

static int
sef_cb_init(int type, sef_init_info_t *info)
{

	return OK;
}

int
main(int argc, char **argv)
{
	message m;
	int fd, r, slot, status;

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();
	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_TRUNC)) < 0)
		return 1;
	/* The messages of the shim go to stderr. */
	dup2(fd, STDERR_FILENO);
	setvbuf(stderr, NULL, _IONBF, 0);

	/* The early configuration access finds the display device. */
	for (slot = 0; slot < 32; slot++) {
		if (pci_cfgregread(0, 0, slot, 0, 0, 4) == 0x11111234)
			break;
	}
	if (slot == 32) {
		fprintf(stderr, "FAIL: pci_cfgregread before fbsdkpi_init() "
		    "does not find the device 1234:1111 on bus 0\n");
		lkpi_vga_failures++;
	}
	fbsdkpi_pci_early();

	/* The SYSINIT of module_init() registers the Linux driver. */
	fbsdkpi_init();
	if ((r = fbsdkpi_pci_init()) != 0) {
		fprintf(stderr, "FAIL: fbsdkpi_pci_init gives %d\n", r);
		lkpi_vga_failures++;
	}
	if (lkpi_vga_probed != 1) {
		fprintf(stderr, "FAIL: the probe of the Linux DRM driver ran "
		    "%d times, not 1\n", lkpi_vga_probed);
		lkpi_vga_failures++;
	}
	lkpi_vga_exit();
	if (lkpi_vga_probed == 1 && lkpi_vga_removed != 1) {
		fprintf(stderr, "FAIL: the remove of the Linux DRM driver ran "
		    "%d times, not 1\n", lkpi_vga_removed);
		lkpi_vga_failures++;
	}

	fprintf(stderr, "%d failures\ndone\n", lkpi_vga_failures);

	for (;;)
		sef_receive_status(ANY, &m, &status);
}
