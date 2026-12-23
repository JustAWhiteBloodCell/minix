/*
 * A KMS driver for the Bochs display of QEMU ("-device bochs-display" and
 * "-vga std", PCI 1234:1111), on the DRM core of drm-kmod (libdrmkpi),
 * LinuxKPI and the FreeBSD driver shim. The service bochs runs it. It
 * gives the harness nodes a DRM device with KMS and dumb buffers, for the
 * modesetting driver of the X server and for Mesa.
 *
 * The device:
 *
 * - BAR 0 is the video memory. The display shows the frame at offset 0,
 *   with the size and the depth of the DISPI registers.
 * - BAR 2 is the MMIO region: the DISPI registers of the Bochs VBE
 *   interface (16 bits each) at 0x500, the VGA ports 0x3c0 to 0x3df at
 *   0x400. "-device bochs-display" has no VGA ports.
 *
 * The driver:
 *
 * - KMS with the atomic helpers: one primary plane (XRGB8888), one CRTC,
 *   one virtual encoder and one virtual connector. The modes come from
 *   drm_add_modes_noedid(), limited by the size of the video memory.
 * - Dumb buffers: GEM objects with shmem pages, as in the DRM test driver
 *   (harness/guest/fbsdkpi/drmtest_drv.c). A plane update copies the
 *   damaged area of the frame buffer to the video memory (a shadow
 *   buffer, as in the Linux drivers ast and mgag200). Clients give the
 *   damage with DRM_IOCTL_MODE_DIRTYFB or with the FB_DAMAGE_CLIPS
 *   property; a page flip copies all of the frame.
 *
 * The device has no vertical blank interrupt: the CRTC sends the event of
 * a commit at once.
 */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/shmem_fs.h>
#include <linux/slab.h>

#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_damage_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_edid.h>
#include <drm/drm_file.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_managed.h>
#include <drm/drm_modeset_helper_vtables.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_vblank.h>

#include <vm/vm.h>
#include <vm/vm_object.h>

#define BOCHS_VENDOR	0x1234
#define BOCHS_DEVICE	0x1111

/* The DISPI registers, at 0x500 of BAR 2. */
#define DISPI_BASE		0x500
#define DISPI_INDEX_ID		0x0
#define DISPI_INDEX_XRES	0x1
#define DISPI_INDEX_YRES	0x2
#define DISPI_INDEX_BPP		0x3
#define DISPI_INDEX_ENABLE	0x4
#define DISPI_INDEX_BANK	0x5
#define DISPI_INDEX_VIRT_WIDTH	0x6
#define DISPI_INDEX_VIRT_HEIGHT	0x7
#define DISPI_INDEX_X_OFFSET	0x8
#define DISPI_INDEX_Y_OFFSET	0x9
#define DISPI_ID0		0xb0c0
#define DISPI_ID5		0xb0c5
#define DISPI_ENABLED		0x01
#define DISPI_LFB_ENABLED	0x40

/* The VGA ports 0x3c0 to 0x3df, at 0x400 of BAR 2. */
#define VGA_BASE		0x400
#define VGA_ATT_W		0x3c0
#define VGA_AR_ENABLE_DISPLAY	0x20

#define BOCHS_BPP		32
#define BOCHS_MAX		4096

struct bochs_device {
	struct drm_device	drm;
	struct drm_plane	plane;
	struct drm_crtc		crtc;
	struct drm_encoder	encoder;
	struct drm_connector	connector;
	void __iomem		*mmio;
	void __iomem		*vram;
	resource_size_t		vram_size;
	bool			has_vga;
};

static struct bochs_device *
to_bochs(struct drm_device *drm)
{

	return (container_of(drm, struct bochs_device, drm));
}

static void
dispi_write(struct bochs_device *bochs, u16 reg, u16 val)
{

	writew(val, (u8 __iomem *)bochs->mmio + DISPI_BASE + (reg << 1));
}

static u16
dispi_read(struct bochs_device *bochs, u16 reg)
{

	return (readw((u8 __iomem *)bochs->mmio + DISPI_BASE + (reg << 1)));
}

/* A dumb buffer: a GEM object with its shmem pages. */
struct bochs_bo {
	struct drm_gem_object	base;
	struct page		**pages;
};

static struct bochs_bo *
to_bochs_bo(struct drm_gem_object *obj)
{

	return (container_of(obj, struct bochs_bo, base));
}

/*
 * GEM objects.
 */
static vm_fault_t
bochs_gem_fault(struct vm_fault *vmf)
{
	struct vm_area_struct *vma = vmf->vma;
	struct bochs_bo *bo = to_bochs_bo(vma->vm_private_data);
	unsigned long i = (vmf->address - vma->vm_start) >> PAGE_SHIFT;
	vm_fault_t ret;

	if (i >= bo->base.size >> PAGE_SHIFT)
		return (VM_FAULT_SIGBUS);
	VM_OBJECT_WLOCK(vma->vm_obj);
	ret = lkpi_vmf_insert_pfn_prot_locked(vma, vmf->address,
	    page_to_pfn(bo->pages[i]), vma->vm_page_prot);
	VM_OBJECT_WUNLOCK(vma->vm_obj);
	return (ret);
}

static const struct vm_operations_struct bochs_gem_vm_ops = {
	.fault = bochs_gem_fault,
	.open = drm_gem_vm_open,
	.close = drm_gem_vm_close,
};

/* The shmem pages of the object, wired while the object exists. */
static int
bochs_gem_get_pages(struct bochs_bo *bo)
{
	unsigned long i, n = bo->base.size >> PAGE_SHIFT;
	struct page *page;

	bo->pages = kcalloc(n, sizeof(*bo->pages), GFP_KERNEL);
	if (bo->pages == NULL)
		return (-ENOMEM);
	for (i = 0; i < n; i++) {
		page = shmem_read_mapping_page(bo->base.filp->f_shmem, i);
		if (IS_ERR(page))
			return (PTR_ERR(page));
		bo->pages[i] = page;
	}
	return (0);
}

static void
bochs_gem_free(struct drm_gem_object *obj)
{
	struct bochs_bo *bo = to_bochs_bo(obj);
	unsigned long i;

	if (bo->pages != NULL) {
		for (i = 0; i < obj->size >> PAGE_SHIFT; i++)
			if (bo->pages[i] != NULL)
				put_page(bo->pages[i]);
		kfree(bo->pages);
	}
	drm_gem_object_release(obj);
	kfree(bo);
}

static const struct drm_gem_object_funcs bochs_gem_funcs = {
	.free = bochs_gem_free,
	.vm_ops = &bochs_gem_vm_ops,
};

static int
bochs_dumb_create(struct drm_file *file, struct drm_device *dev,
    struct drm_mode_create_dumb *args)
{
	struct bochs_bo *bo;
	int error;

	if (args->width == 0 || args->height == 0 ||
	    args->width > BOCHS_MAX || args->height > BOCHS_MAX)
		return (-EINVAL);
	args->pitch = ALIGN(args->width * DIV_ROUND_UP(args->bpp, 8), 64);
	args->size = PAGE_ALIGN((u64)args->pitch * args->height);

	if ((bo = kzalloc(sizeof(*bo), GFP_KERNEL)) == NULL)
		return (-ENOMEM);
	bo->base.funcs = &bochs_gem_funcs;
	if ((error = drm_gem_object_init(dev, &bo->base, args->size)) != 0) {
		kfree(bo);
		return (error);
	}
	if ((error = bochs_gem_get_pages(bo)) != 0) {
		drm_gem_object_put(&bo->base);
		return (error);
	}
	error = drm_gem_handle_create(file, &bo->base, &args->handle);
	/* The handle keeps the object. */
	drm_gem_object_put(&bo->base);
	return (error);
}

/*
 * Copy the rectangle clip of the frame buffer fb to the video memory. The
 * displayed frame has the pitch width * 4 at offset 0. A line of the frame
 * buffer can cross a page boundary of the GEM object: copy each line in
 * parts, one for each page.
 */
static void
bochs_copy_rect(struct bochs_device *bochs, struct drm_framebuffer *fb,
    const struct drm_rect *clip)
{
	struct bochs_bo *bo = to_bochs_bo(fb->obj[0]);
	unsigned int cpp = fb->format->cpp[0];
	unsigned int vpitch = fb->width * cpp;
	size_t len, part, offset;
	u8 __iomem *dst;
	int y;

	len = (size_t)drm_rect_width(clip) * cpp;
	for (y = clip->y1; y < clip->y2; y++) {
		offset = fb->offsets[0] + (size_t)y * fb->pitches[0] +
		    (size_t)clip->x1 * cpp;
		dst = (u8 __iomem *)bochs->vram + (size_t)y * vpitch +
		    (size_t)clip->x1 * cpp;
		for (part = 0; part < len; ) {
			size_t pg = (offset + part) >> PAGE_SHIFT;
			size_t in = (offset + part) & (PAGE_SIZE - 1);
			size_t n = MIN(len - part, PAGE_SIZE - in);

			if (pg >= bo->base.size >> PAGE_SHIFT)
				return;
			memcpy_toio(dst + part,
			    (u8 *)page_address(bo->pages[pg]) + in, n);
			part += n;
		}
	}
}

/*
 * KMS.
 */
static const u32 bochs_formats[] = { DRM_FORMAT_XRGB8888 };

static int
bochs_plane_atomic_check(struct drm_plane *plane,
    struct drm_atomic_state *state)
{
	struct drm_plane_state *new = drm_atomic_get_new_plane_state(state,
	    plane);
	struct bochs_device *bochs = to_bochs(plane->dev);
	struct drm_crtc_state *crtc_state;

	if (new->crtc == NULL)
		crtc_state = NULL;
	else
		crtc_state = drm_atomic_get_new_crtc_state(state, new->crtc);
	if (new->fb != NULL && (resource_size_t)new->fb->width *
	    new->fb->height * new->fb->format->cpp[0] > bochs->vram_size)
		return (-ENOSPC);
	return (drm_atomic_helper_check_plane_state(new, crtc_state,
	    DRM_PLANE_NO_SCALING, DRM_PLANE_NO_SCALING, false, true));
}

static void
bochs_plane_atomic_update(struct drm_plane *plane,
    struct drm_atomic_state *state)
{
	struct drm_plane_state *old = drm_atomic_get_old_plane_state(state,
	    plane);
	struct drm_plane_state *new = drm_atomic_get_new_plane_state(state,
	    plane);
	struct bochs_device *bochs = to_bochs(plane->dev);
	struct drm_atomic_helper_damage_iter iter;
	struct drm_rect clip;

	if (new->fb == NULL || !new->visible)
		return;
	drm_atomic_helper_damage_iter_init(&iter, old, new);
	drm_atomic_for_each_plane_damage(&iter, &clip)
		bochs_copy_rect(bochs, new->fb, &clip);
}

static const struct drm_plane_helper_funcs bochs_plane_helper_funcs = {
	.atomic_check = bochs_plane_atomic_check,
	.atomic_update = bochs_plane_atomic_update,
};

static const struct drm_plane_funcs bochs_plane_funcs = {
	.update_plane = drm_atomic_helper_update_plane,
	.disable_plane = drm_atomic_helper_disable_plane,
	.destroy = drm_plane_cleanup,
	.reset = drm_atomic_helper_plane_reset,
	.atomic_duplicate_state = drm_atomic_helper_plane_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_plane_destroy_state,
};

static int
bochs_crtc_atomic_check(struct drm_crtc *crtc, struct drm_atomic_state *state)
{
	struct drm_crtc_state *new = drm_atomic_get_new_crtc_state(state,
	    crtc);

	if (!new->enable)
		return (0);
	return (drm_atomic_helper_check_crtc_primary_plane(new));
}

static void
bochs_crtc_atomic_enable(struct drm_crtc *crtc, struct drm_atomic_state *state)
{
	struct bochs_device *bochs = to_bochs(crtc->dev);
	struct drm_display_mode *mode = &crtc->state->adjusted_mode;

	if (bochs->has_vga)
		writeb(VGA_AR_ENABLE_DISPLAY, (u8 __iomem *)bochs->mmio +
		    VGA_BASE + VGA_ATT_W - 0x3c0);
	dispi_write(bochs, DISPI_INDEX_ENABLE, 0);
	dispi_write(bochs, DISPI_INDEX_BPP, BOCHS_BPP);
	dispi_write(bochs, DISPI_INDEX_XRES, mode->hdisplay);
	dispi_write(bochs, DISPI_INDEX_YRES, mode->vdisplay);
	dispi_write(bochs, DISPI_INDEX_BANK, 0);
	dispi_write(bochs, DISPI_INDEX_VIRT_WIDTH, mode->hdisplay);
	dispi_write(bochs, DISPI_INDEX_VIRT_HEIGHT, mode->vdisplay);
	dispi_write(bochs, DISPI_INDEX_X_OFFSET, 0);
	dispi_write(bochs, DISPI_INDEX_Y_OFFSET, 0);
	dispi_write(bochs, DISPI_INDEX_ENABLE,
	    DISPI_ENABLED | DISPI_LFB_ENABLED);
}

static void
bochs_crtc_atomic_disable(struct drm_crtc *crtc,
    struct drm_atomic_state *state)
{
	struct bochs_device *bochs = to_bochs(crtc->dev);

	dispi_write(bochs, DISPI_INDEX_ENABLE, 0);
}

/* The device has no vertical blank interrupt: send the event at once. */
static void
bochs_crtc_atomic_flush(struct drm_crtc *crtc, struct drm_atomic_state *state)
{
	struct drm_pending_vblank_event *event = crtc->state->event;

	if (event != NULL) {
		crtc->state->event = NULL;
		spin_lock_irq(&crtc->dev->event_lock);
		drm_crtc_send_vblank_event(crtc, event);
		spin_unlock_irq(&crtc->dev->event_lock);
	}
}

static const struct drm_crtc_helper_funcs bochs_crtc_helper_funcs = {
	.atomic_check = bochs_crtc_atomic_check,
	.atomic_enable = bochs_crtc_atomic_enable,
	.atomic_disable = bochs_crtc_atomic_disable,
	.atomic_flush = bochs_crtc_atomic_flush,
};

static const struct drm_crtc_funcs bochs_crtc_funcs = {
	.set_config = drm_atomic_helper_set_config,
	.page_flip = drm_atomic_helper_page_flip,
	.destroy = drm_crtc_cleanup,
	.reset = drm_atomic_helper_crtc_reset,
	.atomic_duplicate_state = drm_atomic_helper_crtc_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_crtc_destroy_state,
};

static const struct drm_encoder_funcs bochs_encoder_funcs = {
	.destroy = drm_encoder_cleanup,
};

static int
bochs_connector_get_modes(struct drm_connector *connector)
{
	int n;

	n = drm_add_modes_noedid(connector, BOCHS_MAX, BOCHS_MAX);
	drm_set_preferred_mode(connector, 1024, 768);
	return (n);
}

/* A mode must fit in the video memory. */
static enum drm_mode_status
bochs_connector_mode_valid(struct drm_connector *connector,
    struct drm_display_mode *mode)
{
	struct bochs_device *bochs = to_bochs(connector->dev);

	if ((resource_size_t)mode->hdisplay * mode->vdisplay *
	    (BOCHS_BPP / 8) > bochs->vram_size)
		return (MODE_MEM);
	return (MODE_OK);
}

static const struct drm_connector_helper_funcs bochs_connector_helper_funcs = {
	.get_modes = bochs_connector_get_modes,
	.mode_valid = bochs_connector_mode_valid,
};

static const struct drm_connector_funcs bochs_connector_funcs = {
	.fill_modes = drm_helper_probe_single_connector_modes,
	.destroy = drm_connector_cleanup,
	.reset = drm_atomic_helper_connector_reset,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

static const struct drm_framebuffer_funcs bochs_fb_funcs = {
	.destroy = drm_gem_fb_destroy,
	.create_handle = drm_gem_fb_create_handle,
	.dirty = drm_atomic_helper_dirtyfb,
};

static struct drm_framebuffer *
bochs_fb_create(struct drm_device *dev, struct drm_file *file,
    const struct drm_mode_fb_cmd2 *mode_cmd)
{
	struct drm_framebuffer *fb;
	int error;

	if ((fb = kzalloc(sizeof(*fb), GFP_KERNEL)) == NULL)
		return (ERR_PTR(-ENOMEM));
	error = drm_gem_fb_init_with_funcs(dev, fb, file, mode_cmd,
	    &bochs_fb_funcs);
	if (error != 0) {
		kfree(fb);
		return (ERR_PTR(error));
	}
	return (fb);
}

static const struct drm_mode_config_funcs bochs_mode_config_funcs = {
	.fb_create = bochs_fb_create,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

static int
bochs_modeset_init(struct bochs_device *bochs)
{
	struct drm_device *drm = &bochs->drm;
	int error;

	if ((error = drmm_mode_config_init(drm)) != 0)
		return (error);
	drm->mode_config.min_width = 1;
	drm->mode_config.min_height = 1;
	drm->mode_config.max_width = BOCHS_MAX;
	drm->mode_config.max_height = BOCHS_MAX;
	drm->mode_config.preferred_depth = 24;
	drm->mode_config.prefer_shadow = 1;
	drm->mode_config.funcs = &bochs_mode_config_funcs;

	drm_plane_helper_add(&bochs->plane, &bochs_plane_helper_funcs);
	if ((error = drm_universal_plane_init(drm, &bochs->plane, 1,
	    &bochs_plane_funcs, bochs_formats, ARRAY_SIZE(bochs_formats),
	    NULL, DRM_PLANE_TYPE_PRIMARY, NULL)) != 0)
		return (error);
	drm_plane_enable_fb_damage_clips(&bochs->plane);
	drm_crtc_helper_add(&bochs->crtc, &bochs_crtc_helper_funcs);
	if ((error = drm_crtc_init_with_planes(drm, &bochs->crtc,
	    &bochs->plane, NULL, &bochs_crtc_funcs, NULL)) != 0)
		return (error);
	if ((error = drm_encoder_init(drm, &bochs->encoder,
	    &bochs_encoder_funcs, DRM_MODE_ENCODER_VIRTUAL, NULL)) != 0)
		return (error);
	bochs->encoder.possible_crtcs = drm_crtc_mask(&bochs->crtc);
	drm_connector_helper_add(&bochs->connector,
	    &bochs_connector_helper_funcs);
	if ((error = drm_connector_init(drm, &bochs->connector,
	    &bochs_connector_funcs, DRM_MODE_CONNECTOR_VIRTUAL)) != 0)
		return (error);
	if ((error = drm_connector_attach_encoder(&bochs->connector,
	    &bochs->encoder)) != 0)
		return (error);
	drm_mode_config_reset(drm);
	return (0);
}

DEFINE_DRM_GEM_FOPS(bochs_fops);

static const struct drm_driver bochs_driver = {
	.driver_features = DRIVER_GEM | DRIVER_MODESET | DRIVER_ATOMIC,
	.fops = &bochs_fops,
	.dumb_create = bochs_dumb_create,
	.name = "bochs-drm",
	.desc = "Bochs display of QEMU (MINIX-CS)",
	.major = 1,
	.minor = 0,
};

static int
bochs_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct bochs_device *bochs;
	u16 dispi_id;
	int error;

	if ((error = pci_enable_device(pdev)) != 0)
		return (error);
	bochs = devm_drm_dev_alloc(&pdev->dev, &bochs_driver,
	    struct bochs_device, drm);
	if (IS_ERR(bochs))
		return (PTR_ERR(bochs));
	pci_set_drvdata(pdev, bochs);

	bochs->mmio = pci_iomap(pdev, 2, 0);
	bochs->vram_size = pci_resource_len(pdev, 0);
	bochs->vram = ioremap_wc(pci_resource_start(pdev, 0),
	    bochs->vram_size);
	if (bochs->mmio == NULL || bochs->vram == NULL) {
		DRM_ERROR("bochs: cannot map BAR 0 or BAR 2\n");
		return (-ENOMEM);
	}
	dispi_id = dispi_read(bochs, DISPI_INDEX_ID);
	if (dispi_id < DISPI_ID0 || dispi_id > DISPI_ID5) {
		DRM_ERROR("bochs: the DISPI ID is 0x%x\n", dispi_id);
		return (-ENODEV);
	}
	/* "-vga std" is a VGA controller (class 3/0) with the VGA ports. */
	bochs->has_vga = (pdev->class >> 8) == PCI_CLASS_DISPLAY_VGA;

	if ((error = bochs_modeset_init(bochs)) != 0)
		return (error);
	if ((error = drm_dev_register(&bochs->drm, 0)) != 0)
		return (error);
	DRM_INFO("bochs: %lu KB of video memory\n",
	    (unsigned long)(bochs->vram_size / 1024));
	return (0);
}

static void
bochs_remove(struct pci_dev *pdev)
{
	struct bochs_device *bochs = pci_get_drvdata(pdev);

	drm_dev_unregister(&bochs->drm);
	drm_atomic_helper_shutdown(&bochs->drm);
}

static const struct pci_device_id bochs_ids[] = {
	{ PCI_DEVICE(BOCHS_VENDOR, BOCHS_DEVICE) },
	{ 0 }
};

static struct pci_driver bochs_pci_driver = {
	.name = "bochs-drm",
	.id_table = bochs_ids,
	.probe = bochs_probe,
	.remove = bochs_remove,
};

static int __init
bochs_init(void)
{

	return (pci_register_driver(&bochs_pci_driver));
}
module_init(bochs_init);
