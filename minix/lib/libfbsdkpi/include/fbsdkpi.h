/*
 * libfbsdkpi: the FreeBSD kernel programming interface in a process of
 * MINIX-CS. See docs/device-model.md.
 *
 * Compile FreeBSD code with the flags of FBSDKPI_CFLAGS in the Makefile of
 * libfbsdkpi, and link it with -lfbsdkpi -lpthread.
 */
#ifndef _FBSDKPI_H_
#define _FBSDKPI_H_

/*
 * Send the console output of the shim (printf(9), device_printf(9), the
 * message of a panic) to the kernel log, not to standard error. RS starts
 * a system service with no open file descriptors: a service that does not
 * open standard error itself must call this function, before
 * fbsdkpi_init(). It uses libsys.
 */
void	fbsdkpi_log_kernel(void);

/* Run the SYSINIT functions of the program in their order. Call it once,
 * before other FreeBSD functions.
 */
void	fbsdkpi_init(void);

/* Run the handlers of the event vm_lowmem: VM has little free memory. */
void	fbsdkpi_lowmem(void);

/*
 * Run the early PCI quirks of x86: find the stolen memory of an Intel GPU.
 * A driver that uses the result (i915) calls this function before
 * fbsdkpi_init(), because FreeBSD runs the quirks before it loads modules.
 * The first access to the PCI server (this function or fbsdkpi_pci_init())
 * also gives the process the I/O privilege, if the configuration of the
 * service gives IOPENABLE. Only the threads that the process makes after
 * that access get the privilege: a driver that uses I/O ports (inb(),
 * outb()) calls this function before fbsdkpi_init().
 */
void	fbsdkpi_pci_early(void);

/*
 * Attach the PCI bus and the drivers of its devices: the devices that the
 * PCI server gives to the service. Give 0, or ENXIO if there is no bus.
 */
int	fbsdkpi_pci_init(void);

/* The character device (make_dev(9)) with the name, with a reference
 * (release it with dev_rel()); or NULL.
 */
struct cdev;
struct cdev *fbsdkpi_cdev_find(const char *name);

/* The minor of a device in the character driver of the process, or -1. */
int	fbsdkpi_cdev_minor(struct cdev *dev);

/* The minor of the device or of the alias (make_dev_alias(9)) with the
 * name, or -1.
 */
int	fbsdkpi_cdev_name_minor(const char *name);

/*
 * Keep the minors 0 to n-1 for the devices "PREFIX0" to "PREFIX(n-1)", for
 * example the Linux devices of a major ("drm/0" has minor 0). The other
 * devices and the aliases get minors from n. Call it before fbsdkpi_init().
 * Gives 0 or an error number.
 */
int	fbsdkpi_cdev_fixed_minors(const char *prefix, int n);

/* The name of the device of the minor (not of an alias), or NULL. */
const char *fbsdkpi_cdev_minor_name(int minor);

/*
 * Set the function that changes the data of an ioctl from the ABI of
 * MINIX-CS to the ABI of the driver, before the driver gets the request
 * (for example the open(2) flags in the data, which have other values in
 * FreeBSD).
 */
void	fbsdkpi_cdev_ioctl_abi(void (*in)(unsigned long cmd, void *data));

/*
 * Set the function that does the ioctls of the MINIX-CS part of a driver
 * (for example an ioctl that other systems give and the driver does not
 * have). The function gets each ioctl before the driver, with the file
 * operations and the data of the open file (f_ops and f_data of struct
 * file). It gives ENOIOCTL if the driver must do the ioctl, else 0 or an
 * error number.
 */
struct fileops;
void	fbsdkpi_cdev_ioctl_hook(int (*fn)(const struct fileops *ops,
	    void *f_data, unsigned long cmd, void *data));

/*
 * Set the function that gives the thread of a request the credential of the
 * process 'user' (an endpoint). After the request, the thread calls it with
 * -1. Without it, the driver runs each request with the same privileges.
 */
void	fbsdkpi_cdev_cred(void (*set)(int user));

/*
 * Run the character driver of the process: VFS sends the requests of the
 * devices (make_dev(9)) to the process. The calling thread receives the
 * messages of the process; call it after the start of SEF. It does not
 * return. Link the program with -lchardriver.
 */
void	fbsdkpi_cdev_task(void) __attribute__((__noreturn__));

/*
 * Give the TTY service the frame buffer for the consoles: the physical
 * address, the bytes of a line, the size in pixels, the bits of a pixel and
 * the positions of the color bits. An address of 0 tells TTY to stop its
 * use of the frame buffer. Return 0, or -1 if the request cannot be sent.
 */
int	fbsdkpi_tty_fb(unsigned long long addr, unsigned int pitch,
	    unsigned int width, unsigned int height, unsigned int bpp,
	    unsigned int red_pos, unsigned int green_pos, unsigned int blue_pos);

/*
 * The function that a worker thread calls after TTY drew on the frame
 * buffer of fbsdkpi_tty_fb(), or NULL. A display driver that does not see
 * writes to the frame buffer (panel self refresh, compression) marks the
 * frame buffer dirty. The driver sets it before fbsdkpi_tty_fb().
 */
extern void	(*fbsdkpi_tty_drawn)(void);

/*
 * The parts of fbsdkpi_cdev_task(), for a process that has a message loop of
 * its own (libfbsdvfs). One thread, the leader, calls all of them:
 * fbsdkpi_cdev_service() before the first message, fbsdkpi_cdev_message() with
 * each message ('msg' is a message of MINIX-CS) that is not for a different
 * part of the process, and fbsdkpi_cdev_work() before it waits for a message.
 * When there is work, a notification of the process itself wakes the leader.
 */
void	fbsdkpi_cdev_service(void);
void	fbsdkpi_cdev_message(const void *msg, int status);
void	fbsdkpi_cdev_work(void);

#endif /* !_FBSDKPI_H_ */
