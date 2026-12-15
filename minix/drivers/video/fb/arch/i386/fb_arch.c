/*
 * Architecture-dependent part of the framebuffer driver for i386.
 *
 * This file supports the Bochs display interface ("DISPI", also known as
 * BGA) of QEMU ("-vga std" and "-device bochs-display"). It is a PCI device
 * with the linear framebuffer in BAR 0 and the mode registers in the MMIO
 * region of BAR 2. Other emulators with this interface (Bochs, VirtualBox)
 * have no MMIO region, thus the driver does not support them.
 *
 * The legacy I/O ports of the interface (0x1CE and 0x1CF) are not used: the
 * data port is at an odd address, and the kernel refuses unaligned 16-bit
 * port I/O.
 *
 * The driver sets one 32-bit mode at the first open. The default mode is
 * 1024x768. To select a different mode, give the "mode" argument, for
 * example: minix-service up /service/fb -dev /dev/fb0 -args mode=1280x800
 *
 * The virtual screen is two screens high, thus a client can pan between two
 * pages with FBIOPAN_DISPLAY.
 */

#include <minix/chardriver.h>
#include <minix/drivers.h>
#include <minix/fb.h>
#include <minix/log.h>
#include <minix/type.h>
#include <minix/vm.h>
#include <machine/pci.h>
#include <sys/mman.h>
#include <stdlib.h>
#include <string.h>
#include <dev/videomode/videomode.h>
#include <dev/videomode/edidvar.h>
#include "fb.h"

/* The MMIO region (BAR 2) has the DISPI registers at this offset. */
#define DISPI_MMIO_OFFSET	0x500
#define DISPI_MMIO_SIZE		0x1000

/* DISPI register indexes. */
#define DISPI_ID		0x0
#define DISPI_XRES		0x1
#define DISPI_YRES		0x2
#define DISPI_BPP		0x3
#define DISPI_ENABLE		0x4
#define DISPI_VIRT_WIDTH	0x6
#define DISPI_VIRT_HEIGHT	0x7
#define DISPI_X_OFFSET		0x8
#define DISPI_Y_OFFSET		0x9
#define DISPI_VIDEO_MEMORY_64K	0xA

/* Values of the DISPI registers. */
#define DISPI_ID_MIN		0xB0C0	/* First interface version */
#define DISPI_ID_MAX		0xB0CF
#define DISPI_ENABLED		0x01
#define DISPI_LFB_ENABLED	0x40

#define DISPI_MAX_XRES		2560
#define DISPI_MAX_YRES		1600

#define DEFAULT_XRES		1024
#define DEFAULT_YRES		768
#define BITS_PER_PIXEL		32
#define PAGES_NR		2

static struct log log = {
	.name = "fb",
	.log_level = LEVEL_INFO,
	.log_func = default_log
};

static int initialized = 0;
static volatile u16_t *dispi_regs;	/* DISPI registers, mapped */
static vir_bytes fb_vir;		/* Framebuffer, mapped in this process */
static size_t fb_size;			/* Bytes of the virtual screen */
static struct fb_fix_screeninfo fbfs;
static struct fb_var_screeninfo fbvs;

static u16_t
dispi_read(u16_t index)
{
	return dispi_regs[index];
}

static void
dispi_write(u16_t index, u16_t value)
{
	dispi_regs[index] = value;
}

/*
 * Get the screen size from the "mode" argument ("WIDTHxHEIGHT"). If there is
 * no argument, or if it is not valid, use the default size.
 */
static void
get_mode(u32_t *xres, u32_t *yres)
{
	char arg[32], *end;
	unsigned long x, y;

	*xres = DEFAULT_XRES;
	*yres = DEFAULT_YRES;

	if (env_get_param("mode", arg, sizeof(arg)) != OK)
		return;

	x = strtoul(arg, &end, 10);
	if (*end != 'x')
		goto invalid;
	y = strtoul(end + 1, &end, 10);
	if (*end != '\0' || x == 0 || y == 0 || x > DISPI_MAX_XRES ||
	    y > DISPI_MAX_YRES || x % 8 != 0)
		goto invalid;

	*xres = x;
	*yres = y;
	return;

invalid:
	log_warn(&log, "mode \"%s\" is not valid, using %ux%u\n", arg,
	    DEFAULT_XRES, DEFAULT_YRES);
}

/*
 * Find the DISPI device on the PCI bus and map its registers. Return the
 * physical address and the size of its framebuffer.
 */
static int
find_device(phys_bytes *base, size_t *size)
{
	int devind, ioflag;
	u16_t vid, did;
	phys_bytes bar_base, bar_size, mmio_base, mmio_size;
	vir_bytes mmio;

	pci_init();

	/* The PCI driver shows only the devices of our system.conf entry. */
	if (pci_first_dev(&devind, &vid, &did) != 1) {
		log_warn(&log, "no Bochs display device found\n");
		return ENXIO;
	}

	pci_reserve(devind);

	if (pci_get_bar(devind, PCI_BAR, &bar_base, &bar_size, &ioflag) != OK ||
	    ioflag) {
		log_warn(&log, "framebuffer BAR is not valid\n");
		return ENXIO;
	}

	/* MINIX counts the BAR names from 1: PCI_BAR_3 is BAR 2. */
	if (pci_get_bar(devind, PCI_BAR_3, &mmio_base, &mmio_size,
	    &ioflag) != OK || ioflag || mmio_size < DISPI_MMIO_SIZE) {
		log_warn(&log, "device has no MMIO registers\n");
		return ENXIO;
	}

	mmio = (vir_bytes) vm_map_phys(SELF, (void *)(uintptr_t) mmio_base,
	    DISPI_MMIO_SIZE);
	if (mmio == (vir_bytes) MAP_FAILED) {
		log_warn(&log, "cannot map the MMIO registers\n");
		return ENOMEM;
	}
	dispi_regs = (volatile u16_t *) (mmio + DISPI_MMIO_OFFSET);

	*base = bar_base;
	*size = bar_size;
	return OK;
}

static void
set_mode(void)
{
	dispi_write(DISPI_ENABLE, 0);
	dispi_write(DISPI_XRES, fbvs.xres);
	dispi_write(DISPI_YRES, fbvs.yres);
	dispi_write(DISPI_BPP, fbvs.bits_per_pixel);
	dispi_write(DISPI_VIRT_WIDTH, fbvs.xres_virtual);
	dispi_write(DISPI_VIRT_HEIGHT, fbvs.yres_virtual);
	dispi_write(DISPI_X_OFFSET, 0);
	dispi_write(DISPI_Y_OFFSET, fbvs.yoffset);
	dispi_write(DISPI_ENABLE, DISPI_ENABLED | DISPI_LFB_ENABLED);
}

int
arch_fb_init(int minor, struct edid_info *UNUSED(info))
{
	phys_bytes base;
	size_t bar_size, vram_size;
	u16_t id;
	u32_t xres, yres;
	int r;

	if (minor != 0) return ENXIO;
	if (initialized) return OK;

	if ((r = find_device(&base, &bar_size)) != OK)
		return r;

	id = dispi_read(DISPI_ID);
	if (id < DISPI_ID_MIN || id > DISPI_ID_MAX) {
		log_warn(&log, "DISPI interface not found (id 0x%x)\n", id);
		return ENXIO;
	}

	/* Older interface versions do not report the memory size. */
	vram_size = (size_t) dispi_read(DISPI_VIDEO_MEMORY_64K) << 16;
	if (vram_size == 0 || vram_size > bar_size)
		vram_size = bar_size;

	get_mode(&xres, &yres);

	memset(&fbvs, 0, sizeof(fbvs));
	fbvs.xres = xres;
	fbvs.yres = yres;
	fbvs.xres_virtual = xres;
	fbvs.yres_virtual = yres * PAGES_NR;
	fbvs.bits_per_pixel = BITS_PER_PIXEL;
	fbvs.red.offset = 16;
	fbvs.red.length = 8;
	fbvs.green.offset = 8;
	fbvs.green.length = 8;
	fbvs.blue.offset = 0;
	fbvs.blue.length = 8;

	fb_size = fbvs.xres_virtual * fbvs.yres_virtual *
	    (fbvs.bits_per_pixel / 8);
	if (fb_size > vram_size) {
		log_warn(&log, "%ux%u needs %u bytes, video memory has %u\n",
		    xres, yres, fb_size, vram_size);
		return ENOMEM;
	}

	fb_vir = (vir_bytes) vm_map_phys(SELF, (void *) base, fb_size);
	if (fb_vir == (vir_bytes) MAP_FAILED) {
		log_warn(&log, "cannot map the framebuffer\n");
		return ENOMEM;
	}

	memset(&fbfs, 0, sizeof(fbfs));
	strlcpy(fbfs.id, "bochs-dispi", sizeof(fbfs.id));
	fbfs.ypanstep = 1;
	fbfs.line_length = fbvs.xres_virtual * (fbvs.bits_per_pixel / 8);
	/*
	 * Give the physical address of the framebuffer, so that a client
	 * (such as an X server) can map it through /dev/pci.
	 */
	fbfs.mmio_start = base;
	fbfs.mmio_len = fb_size;

	set_mode();

	log_info(&log, "%ux%u, %u bpp, framebuffer at 0x%lx\n", xres, yres,
	    fbvs.bits_per_pixel, base);

	initialized = 1;
	return OK;
}

int
arch_get_device(int minor, struct device *dev)
{
	if (!initialized || minor != 0) return ENXIO;

	dev->dv_base = fb_vir;
	dev->dv_size = fb_size;
	return OK;
}

int
arch_get_varscreeninfo(int minor, struct fb_var_screeninfo *fbvsp)
{
	if (!initialized || minor != 0) return ENXIO;

	*fbvsp = fbvs;
	return OK;
}

int
arch_put_varscreeninfo(int minor, struct fb_var_screeninfo *fbvsp)
{
	if (!initialized || minor != 0) return ENXIO;

	/* Only the vertical pan offset can change. */
	if (fbvsp->yoffset > fbvs.yres_virtual - fbvs.yres)
		return EINVAL;

	fbvs.yoffset = fbvsp->yoffset;
	dispi_write(DISPI_Y_OFFSET, fbvs.yoffset);
	return OK;
}

int
arch_get_fixscreeninfo(int minor, struct fb_fix_screeninfo *fbfsp)
{
	if (!initialized || minor != 0) return ENXIO;

	*fbfsp = fbfs;
	return OK;
}

int
arch_pan_display(int minor, struct fb_var_screeninfo *fbvsp)
{
	return arch_put_varscreeninfo(minor, fbvsp);
}
