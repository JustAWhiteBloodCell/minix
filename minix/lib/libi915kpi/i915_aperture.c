/*
 * The GTT aperture of i915 for MINIX-CS.
 *
 * A GTT mmap of i915 (vm_fault_gtt()) puts the pages of the aperture into
 * the mapping of the process. LinuxKPI needs a fictitious page for each of
 * them (PHYS_TO_VM_PAGE()). FreeBSD registers only the frame buffer of the
 * fbdev emulation (intel_fbdev.c). Thus the i915 process registers all of
 * the mappable aperture of each device after the attach. The frame buffer
 * of the fbdev emulation is in the aperture: the shim accepts a range that
 * contains a different range (see vm_phys_fictitious_reg_range()).
 */
#include <drm/drm_drv.h>
#include <drm/drm_file.h>

#include "i915_drv.h"
#include "gt/intel_gt.h"
#include "i915kpi.h"

#include <vm/vm.h>
#include <vm/vm_phys.h>

/* The minors of the DRM core (drm_drv.c). */
extern struct xarray drm_minors_xa;

int
i915_minix_aperture(void)
{
	struct drm_minor *minor;
	struct i915_ggtt *ggtt;
	unsigned int id;
	int error = 0;

	/* The primary minors: one for each device. */
	for (id = 0; id < 64 && error == 0; id++) {
		minor = drm_minor_acquire(&drm_minors_xa, id);
		if (IS_ERR(minor))
			continue;
		ggtt = to_gt(to_i915(minor->dev))->ggtt;
		if (ggtt->mappable_end != 0)
			error = vm_phys_fictitious_reg_range(ggtt->gmadr.start,
			    ggtt->gmadr.start + ggtt->mappable_end,
			    VM_MEMATTR_WRITE_COMBINING);
		drm_minor_release(minor);
	}
	return (error);
}
