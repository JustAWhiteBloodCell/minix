/*
 * The interface of libi915kpi for the main program of the i915 process.
 */
#ifndef _I915KPI_H_
#define _I915KPI_H_

/*
 * Register the GTT aperture of each i915 device as fictitious pages, so
 * that the GTT mmap of i915 can put aperture pages into the mappings of
 * processes. Call it after the PCI bus of the shim attached the GPUs.
 * Gives 0 or an error number.
 */
int	i915_minix_aperture(void);

#endif /* !_I915KPI_H_ */
