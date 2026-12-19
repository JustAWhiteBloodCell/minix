/*
 * The console of the frame buffer (vt(4)) for the DRM core. FreeBSD stops
 * its vt(4) console on the frame buffer of the firmware before a DRM driver
 * takes the device, and starts it again after. MINIX-CS has no vt(4)
 * console on the frame buffer of the GPU: there is nothing to stop.
 */
#include <linux/types.h>

#include "drm_os_freebsd.h"

void
vt_freeze_main_vd(struct apertures_struct *a __unused)
{
}

void
vt_unfreeze_main_vd(void)
{
}
