/*
 * The console on the frame buffer of a DRM driver (the fbdev emulation of
 * drm_fb_helper.c), for MINIX-CS.
 *
 * FreeBSD gives the frame buffer of the fbdev emulation to its vt(4)
 * console (linux_fb.c of drm-kmod). In MINIX-CS the consoles are in the TTY
 * service. This file gives the frame buffer to TTY with a TTY_FB_SET
 * request: TTY maps the frame buffer (physical memory in the GTT aperture
 * of the GPU) and draws the text of the consoles on it. TTY draws all of
 * the text: the drawing functions of fbdev (cfb_*, sys_*) are not used.
 *
 * When the driver takes the display from the firmware
 * (remove_conflicting_pci_framebuffers()), the VGA text mode or the frame
 * buffer of the firmware is not on the screen any more. TTY keeps the text
 * in memory until the driver gives its frame buffer.
 *
 * The DRM core shows the frame buffer again when the last program closes
 * the device (drm_lastclose(), for example at the end of Xorg). TTY draws on
 * the frame buffer also while a program shows its own frame buffer.
 *
 * The GPU does not see the writes of TTY. i915, for example, keeps the last
 * image in the panel (panel self refresh) or compresses the frame buffer,
 * and the screen does not change. Thus TTY tells the driver after each
 * change (fbsdkpi_tty_drawn), and this file marks all of the frame buffer
 * dirty (drm_fb_helper_damage_area()), as the drawing functions of fbdev
 * do.
 */
#include <linux/types.h>
#include <linux/fb.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <video/cmdline.h>

#include <drm/drm_fb_helper.h>

#include <fbsdkpi.h>

#include "drm_os_freebsd.h"

/*
 * Send the frame buffer of 'info' to TTY, or tell TTY to stop its use of
 * the frame buffer if 'info' is NULL.
 */
static int
fb_send_tty(const struct linux_fb_info *info)
{
	int r;

	if (info == NULL)
		r = fbsdkpi_tty_fb(0, 0, 0, 0, 0, 0, 0, 0);
	else
		r = fbsdkpi_tty_fb(info->fix.smem_start, info->fix.line_length,
		    info->var.xres, info->var.yres, info->var.bits_per_pixel,
		    info->var.red.offset, info->var.green.offset,
		    info->var.blue.offset);
	if (r != 0) {
		printf("drm: cannot send the frame buffer to TTY\n");
		return (-EIO);
	}
	return (0);
}

/* The frame buffer that TTY draws on, or NULL. */
static struct linux_fb_info *tty_info;
static DEFINE_MUTEX(tty_info_lock);

/* TTY drew on the frame buffer: a worker thread of the shim calls this. */
static void
fb_tty_drawn(void)
{
	mutex_lock(&tty_info_lock);
	if (tty_info != NULL)
		drm_fb_helper_damage_area(tty_info, 0, 0, tty_info->var.xres,
		    tty_info->var.yres);
	mutex_unlock(&tty_info_lock);
}

/* Give the frame buffer 'info' to TTY, or take it away ('info' NULL). */
static int
fb_set_tty(struct linux_fb_info *info)
{
	mutex_lock(&tty_info_lock);
	tty_info = info;
	fbsdkpi_tty_drawn = fb_tty_drawn;
	mutex_unlock(&tty_info_lock);
	return (fb_send_tty(info));
}

void
vt_freeze_main_vd(struct apertures_struct *a __unused)
{
}

void
vt_unfreeze_main_vd(void)
{
}

struct linux_fb_info *
framebuffer_alloc(size_t size, struct device *dev)
{
	struct linux_fb_info *info;

	info = kzalloc(sizeof(*info) + size, GFP_KERNEL);
	if (info == NULL)
		return (NULL);
	if (size != 0)
		info->par = info + 1;
	info->device = dev;
	return (info);
}

void
framebuffer_release(struct linux_fb_info *info)
{
	if (info == NULL)
		return;
	kfree(info->apertures);
	kfree(info);
}

int
remove_conflicting_framebuffers(struct apertures_struct *a __unused,
    const char *name __unused, bool primary __unused)
{
	return (fb_set_tty(NULL));
}

int
remove_conflicting_pci_framebuffers(struct pci_dev *pdev __unused,
    const char *name __unused)
{
	return (fb_set_tty(NULL));
}

int
linux_register_framebuffer(struct linux_fb_info *info)
{
	return (fb_set_tty(info));
}

int
linux_unregister_framebuffer(struct linux_fb_info *info)
{
	fb_set_tty(NULL);
	if (info->fbops->fb_destroy != NULL)
		info->fbops->fb_destroy(info);
	return (0);
}

int
linux_fb_get_options(const char *connector_name, char **option)
{
	*option = __DECONST(char *, video_get_options(connector_name));
	return (*option != NULL ? 0 : -ENOENT);
}

/* The drawing functions of fbdev: TTY draws the text itself. */
void
cfb_fillrect(struct linux_fb_info *info __unused,
    const struct fb_fillrect *rect __unused)
{
}

void
cfb_copyarea(struct linux_fb_info *info __unused,
    const struct fb_copyarea *area __unused)
{
}

void
cfb_imageblit(struct linux_fb_info *info __unused,
    const struct fb_image *image __unused)
{
}

void
sys_fillrect(struct linux_fb_info *info __unused,
    const struct fb_fillrect *rect __unused)
{
}

void
sys_copyarea(struct linux_fb_info *info __unused,
    const struct fb_copyarea *area __unused)
{
}

void
sys_imageblit(struct linux_fb_info *info __unused,
    const struct fb_image *image __unused)
{
}

/* No program reads or writes the frame buffer through an fbdev device. */
ssize_t
fb_sys_read(struct linux_fb_info *info __unused, char __user *buf __unused,
    size_t count __unused, loff_t *ppos __unused)
{
	return (-ENODEV);
}

ssize_t
fb_sys_write(struct linux_fb_info *info __unused,
    const char __user *buf __unused, size_t count __unused,
    loff_t *ppos __unused)
{
	return (-ENODEV);
}

ssize_t
fb_io_read(struct linux_fb_info *info __unused, char __user *buf __unused,
    size_t count __unused, loff_t *ppos __unused)
{
	return (-ENODEV);
}

ssize_t
fb_io_write(struct linux_fb_info *info __unused,
    const char __user *buf __unused, size_t count __unused,
    loff_t *ppos __unused)
{
	return (-ENODEV);
}

int
fb_deferred_io_mmap(struct linux_fb_info *info __unused,
    struct vm_area_struct *vma __unused)
{
	return (-ENODEV);
}
