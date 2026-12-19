/*
 * The parts of i915 for MINIX-CS.
 *
 * debugfs: MINIX-CS has no debugfs, thus the GT has no debugfs files
 * (intel_gt_debugfs.c is not in the library).
 *
 * The GTT of gen2 to gen5 GPUs: FreeBSD gives it with the AGP driver
 * (agp_i810), which the shim does not have. i915 uses these functions only
 * for those GPUs (intel_gmch_probe()), thus a call stops the driver.
 */
#include <sys/param.h>
#include <sys/systm.h>

#include <dev/agp/agp_i810.h>

#include "gt/intel_gt_debugfs.h"

void
intel_gt_debugfs_register(struct intel_gt *gt __unused)
{
}

void
intel_gt_debugfs_register_files(struct dentry *root __unused,
    const struct intel_gt_debugfs_file *files __unused,
    unsigned long count __unused, void *data __unused)
{
}

#define NOAGP(f)	panic("%s: gen2 to gen5 GPUs need agp_i810", #f)

struct intel_gtt *
intel_gtt_get(void)
{

	NOAGP(intel_gtt_get);
}

int
intel_gtt_chipset_flush(void)
{

	NOAGP(intel_gtt_chipset_flush);
}

void
intel_gtt_clear_range(u_int first_entry __unused, u_int num_entries __unused)
{

	NOAGP(intel_gtt_clear_range);
}

void
intel_gtt_install_pte(u_int index __unused, vm_paddr_t addr __unused,
    u_int flags __unused)
{

	NOAGP(intel_gtt_install_pte);
}

u_int32_t
intel_gtt_read_pte(u_int entry __unused)
{

	NOAGP(intel_gtt_read_pte);
}
