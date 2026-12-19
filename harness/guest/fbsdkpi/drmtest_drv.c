/*
 * A DRM driver on the DRM core of drm-kmod (libdrmkpi), LinuxKPI and the
 * FreeBSD driver shim, for drmtest.c. drmtest_main.c runs it in a system
 * service. The driver is a PCI driver for the edu device of QEMU (the
 * device only gives the driver a parent device). It has:
 *
 * - KMS with the atomic helpers: one primary plane (XRGB8888), one CRTC,
 *   one virtual encoder and one virtual connector with the modes of
 *   drm_add_modes_noedid() (preferred mode 1024x768).
 * - Dumb buffers: GEM objects with shmem pages (drm_gem_object_init(),
 *   shmem_read_mapping_page()), as the drivers of drm-kmod use them: the
 *   page helpers of the Linux GEM core are not in drm-kmod. mmap(2) of a
 *   buffer goes through a fault handler that inserts the shmem page
 *   (vmf_insert_pfn()).
 *
 * The driver writes a line for each enable of the CRTC and each update of
 * the plane with a frame buffer, and a "FAIL:" line for each failure.
 *
 * The program is Linux kernel code. Compile it with DRMKPI_CC
 * (harness/mxh/suites.py).
 */
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/shmem_fs.h>
#include <linux/slab.h>

#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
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

#define EDU_VENDOR	0x1234
#define EDU_DEVICE	0x11e8

int		dt_failures;
int		dt_probed;
struct drm_device *dt_drm;

#define FAIL(...) do {						\
	printf("FAIL: " __VA_ARGS__);				\
	dt_failures++;						\
} while (0)

struct dt_device {
	struct drm_device	drm;
	struct drm_plane	plane;
	struct drm_crtc		crtc;
	struct drm_encoder	encoder;
	struct drm_connector	connector;
};

/* A dumb buffer: a GEM object with its shmem pages. */
struct dt_bo {
	struct drm_gem_object	base;
	struct page		**pages;
};

static struct dt_bo *
to_dt_bo(struct drm_gem_object *obj)
{

	return (container_of(obj, struct dt_bo, base));
}

/*
 * GEM objects.
 */
static vm_fault_t
dt_gem_fault(struct vm_fault *vmf)
{
	struct vm_area_struct *vma = vmf->vma;
	struct dt_bo *bo = to_dt_bo(vma->vm_private_data);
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

static const struct vm_operations_struct dt_gem_vm_ops = {
	.fault = dt_gem_fault,
	.open = drm_gem_vm_open,
	.close = drm_gem_vm_close,
};

/* The shmem pages of the object, wired while the object exists. */
static int
dt_gem_get_pages(struct dt_bo *bo)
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
dt_gem_free(struct drm_gem_object *obj)
{
	struct dt_bo *bo = to_dt_bo(obj);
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

static const struct drm_gem_object_funcs dt_gem_funcs = {
	.free = dt_gem_free,
	.vm_ops = &dt_gem_vm_ops,
};

static int
dt_dumb_create(struct drm_file *file, struct drm_device *dev,
    struct drm_mode_create_dumb *args)
{
	struct dt_bo *bo;
	int error;

	args->pitch = ALIGN(args->width * DIV_ROUND_UP(args->bpp, 8), 64);
	args->size = PAGE_ALIGN((u64)args->pitch * args->height);
	if (args->size == 0)
		return (-EINVAL);

	if ((bo = kzalloc(sizeof(*bo), GFP_KERNEL)) == NULL)
		return (-ENOMEM);
	bo->base.funcs = &dt_gem_funcs;
	if ((error = drm_gem_object_init(dev, &bo->base, args->size)) != 0) {
		kfree(bo);
		return (error);
	}
	if ((error = dt_gem_get_pages(bo)) != 0) {
		drm_gem_object_put(&bo->base);
		return (error);
	}
	error = drm_gem_handle_create(file, &bo->base, &args->handle);
	/* The handle keeps the object. */
	drm_gem_object_put(&bo->base);
	return (error);
}

/*
 * KMS.
 */
static const u32 dt_formats[] = { DRM_FORMAT_XRGB8888 };

static void
dt_plane_atomic_update(struct drm_plane *plane, struct drm_atomic_state *state)
{
	struct drm_plane_state *new = drm_atomic_get_new_plane_state(state,
	    plane);

	if (new->fb != NULL)
		printf("drmtest: plane update: frame buffer %u, %ux%u\n",
		    new->fb->base.id, new->fb->width, new->fb->height);
}

static const struct drm_plane_helper_funcs dt_plane_helper_funcs = {
	.atomic_update = dt_plane_atomic_update,
};

static const struct drm_plane_funcs dt_plane_funcs = {
	.update_plane = drm_atomic_helper_update_plane,
	.disable_plane = drm_atomic_helper_disable_plane,
	.destroy = drm_plane_cleanup,
	.reset = drm_atomic_helper_plane_reset,
	.atomic_duplicate_state = drm_atomic_helper_plane_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_plane_destroy_state,
};

static void
dt_crtc_atomic_enable(struct drm_crtc *crtc, struct drm_atomic_state *state)
{
	struct drm_display_mode *mode = &crtc->state->adjusted_mode;

	printf("drmtest: CRTC enable: %dx%d\n", mode->hdisplay,
	    mode->vdisplay);
}

static void
dt_crtc_atomic_disable(struct drm_crtc *crtc, struct drm_atomic_state *state)
{
}

/* The device has no vertical blank interrupt: send the event at once. */
static void
dt_crtc_atomic_flush(struct drm_crtc *crtc, struct drm_atomic_state *state)
{
	struct drm_pending_vblank_event *event = crtc->state->event;

	if (event != NULL) {
		crtc->state->event = NULL;
		spin_lock_irq(&crtc->dev->event_lock);
		drm_crtc_send_vblank_event(crtc, event);
		spin_unlock_irq(&crtc->dev->event_lock);
	}
}

static const struct drm_crtc_helper_funcs dt_crtc_helper_funcs = {
	.atomic_enable = dt_crtc_atomic_enable,
	.atomic_disable = dt_crtc_atomic_disable,
	.atomic_flush = dt_crtc_atomic_flush,
};

static const struct drm_crtc_funcs dt_crtc_funcs = {
	.set_config = drm_atomic_helper_set_config,
	.page_flip = drm_atomic_helper_page_flip,
	.destroy = drm_crtc_cleanup,
	.reset = drm_atomic_helper_crtc_reset,
	.atomic_duplicate_state = drm_atomic_helper_crtc_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_crtc_destroy_state,
};

static const struct drm_encoder_funcs dt_encoder_funcs = {
	.destroy = drm_encoder_cleanup,
};

static int
dt_connector_get_modes(struct drm_connector *connector)
{
	int n;

	n = drm_add_modes_noedid(connector, 1920, 1200);
	drm_set_preferred_mode(connector, 1024, 768);
	return (n);
}

static const struct drm_connector_helper_funcs dt_connector_helper_funcs = {
	.get_modes = dt_connector_get_modes,
};

static const struct drm_connector_funcs dt_connector_funcs = {
	.fill_modes = drm_helper_probe_single_connector_modes,
	.destroy = drm_connector_cleanup,
	.reset = drm_atomic_helper_connector_reset,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

static const struct drm_framebuffer_funcs dt_fb_funcs = {
	.destroy = drm_gem_fb_destroy,
	.create_handle = drm_gem_fb_create_handle,
};

static struct drm_framebuffer *
dt_fb_create(struct drm_device *dev, struct drm_file *file,
    const struct drm_mode_fb_cmd2 *mode_cmd)
{
	struct drm_framebuffer *fb;
	int error;

	if ((fb = kzalloc(sizeof(*fb), GFP_KERNEL)) == NULL)
		return (ERR_PTR(-ENOMEM));
	error = drm_gem_fb_init_with_funcs(dev, fb, file, mode_cmd,
	    &dt_fb_funcs);
	if (error != 0) {
		kfree(fb);
		return (ERR_PTR(error));
	}
	return (fb);
}

static const struct drm_mode_config_funcs dt_mode_config_funcs = {
	.fb_create = dt_fb_create,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

static int
dt_modeset_init(struct dt_device *dt)
{
	struct drm_device *drm = &dt->drm;
	int error;

	if ((error = drmm_mode_config_init(drm)) != 0)
		return (error);
	drm->mode_config.min_width = 1;
	drm->mode_config.min_height = 1;
	drm->mode_config.max_width = 4096;
	drm->mode_config.max_height = 4096;
	drm->mode_config.funcs = &dt_mode_config_funcs;

	drm_plane_helper_add(&dt->plane, &dt_plane_helper_funcs);
	if ((error = drm_universal_plane_init(drm, &dt->plane, 1,
	    &dt_plane_funcs, dt_formats, ARRAY_SIZE(dt_formats), NULL,
	    DRM_PLANE_TYPE_PRIMARY, NULL)) != 0)
		return (error);
	drm_crtc_helper_add(&dt->crtc, &dt_crtc_helper_funcs);
	if ((error = drm_crtc_init_with_planes(drm, &dt->crtc, &dt->plane,
	    NULL, &dt_crtc_funcs, NULL)) != 0)
		return (error);
	if ((error = drm_encoder_init(drm, &dt->encoder, &dt_encoder_funcs,
	    DRM_MODE_ENCODER_VIRTUAL, NULL)) != 0)
		return (error);
	dt->encoder.possible_crtcs = drm_crtc_mask(&dt->crtc);
	drm_connector_helper_add(&dt->connector, &dt_connector_helper_funcs);
	if ((error = drm_connector_init(drm, &dt->connector,
	    &dt_connector_funcs, DRM_MODE_CONNECTOR_VIRTUAL)) != 0)
		return (error);
	if ((error = drm_connector_attach_encoder(&dt->connector,
	    &dt->encoder)) != 0)
		return (error);
	drm_mode_config_reset(drm);
	return (0);
}

DEFINE_DRM_GEM_FOPS(dt_fops);

static const struct drm_driver dt_driver = {
	.driver_features = DRIVER_GEM | DRIVER_MODESET | DRIVER_ATOMIC,
	.fops = &dt_fops,
	.dumb_create = dt_dumb_create,
	.name = "drmtest",
	.desc = "DRM test driver of MINIX-CS",
	.major = 1,
	.minor = 0,
};

static int
dt_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct dt_device *dt;
	int error;

	dt_probed++;
	if ((error = pci_enable_device(pdev)) != 0) {
		FAIL("cannot enable the device: %d\n", error);
		return (error);
	}
	dt = devm_drm_dev_alloc(&pdev->dev, &dt_driver, struct dt_device,
	    drm);
	if (IS_ERR(dt)) {
		FAIL("devm_drm_dev_alloc gives %ld\n", PTR_ERR(dt));
		return (PTR_ERR(dt));
	}
	pci_set_drvdata(pdev, dt);
	if ((error = dt_modeset_init(dt)) != 0) {
		FAIL("the KMS initialization gives %d\n", error);
		return (error);
	}
	if ((error = drm_dev_register(&dt->drm, 0)) != 0) {
		FAIL("drm_dev_register gives %d\n", error);
		return (error);
	}
	dt_drm = &dt->drm;
	return (0);
}

static void
dt_remove(struct pci_dev *pdev)
{
	struct dt_device *dt = pci_get_drvdata(pdev);

	drm_dev_unregister(&dt->drm);
	drm_atomic_helper_shutdown(&dt->drm);
}

static const struct pci_device_id dt_ids[] = {
	{ PCI_DEVICE(EDU_VENDOR, EDU_DEVICE) },
	{ 0 }
};

static struct pci_driver dt_pci_driver = {
	.name = "drmtest",
	.id_table = dt_ids,
	.probe = dt_probe,
	.remove = dt_remove,
};

static int __init
dt_init(void)
{

	return (pci_register_driver(&dt_pci_driver));
}
module_init(dt_init);
