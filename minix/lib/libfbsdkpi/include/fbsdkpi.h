/*
 * libfbsdkpi: the FreeBSD kernel programming interface in a process of
 * MINIX-CS. See docs/device-model.md.
 *
 * Compile FreeBSD code with the flags of FBSDKPI_CFLAGS in the Makefile of
 * libfbsdkpi, and link it with -lfbsdkpi -lpthread.
 */
#ifndef _FBSDKPI_H_
#define _FBSDKPI_H_

/* Run the SYSINIT functions of the program in their order. Call it once,
 * before other FreeBSD functions.
 */
void	fbsdkpi_init(void);

/*
 * Attach the PCI bus and the drivers of its devices: the devices that the
 * PCI server gives to the service. Give 0, or ENXIO if there is no bus.
 */
int	fbsdkpi_pci_init(void);

#endif /* !_FBSDKPI_H_ */
