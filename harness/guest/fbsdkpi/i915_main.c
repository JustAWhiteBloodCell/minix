/*
 * A system service with the i915 driver of drm-kmod (libi915kpi) on the
 * DRM core (libdrmkpi), LinuxKPI and the FreeBSD driver shim. i915.sh
 * starts it with RS on a node with no Intel GPU: the service links with all
 * of i915, starts the driver (module_init(), pci_register_driver()) and
 * writes "started" to the file that its first argument gives, or a "FAIL:"
 * line. The stolen memory of the GPU (pci_early_quirks()) must be 0,
 * because there is no Intel GPU.
 */
#include <minix/drivers.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include <fbsdkpi/fbsdkpi.h>

extern unsigned long intel_graphics_stolen_base, intel_graphics_stolen_size;
extern unsigned long tsc_freq;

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

	/* The SYSINITs of module_init() start the DRM core and register
	 * i915.
	 */
	fbsdkpi_init();
	if ((r = fbsdkpi_pci_init()) != 0) {
		fprintf(stderr, "FAIL: fbsdkpi_pci_init gives %d\n", r);
		return 1;
	}
	if (intel_graphics_stolen_base != 0 || intel_graphics_stolen_size != 0)
		fprintf(stderr, "FAIL: stolen memory %#lx, %#lx with no Intel "
		    "GPU\n", intel_graphics_stolen_base,
		    intel_graphics_stolen_size);
	/* The TSC of a node runs at more than 100 MHz. */
	if (tsc_freq < 100000000)
		fprintf(stderr, "FAIL: TSC frequency %lu Hz\n", tsc_freq);
	fprintf(stderr, "started\n");
	fbsdkpi_cdev_task();
}
