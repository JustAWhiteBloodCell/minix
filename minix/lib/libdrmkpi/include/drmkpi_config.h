/*
 * The configuration of drm-kmod for MINIX-CS (the CONFIG_ options of
 * kconfig.mk in drm-kmod): the options that i915 uses. libdrmkpi and each
 * DRM driver compile with this header first, because the options change
 * the layout of the structures of the DRM core.
 */
#ifndef _DRMKPI_CONFIG_H_
#define _DRMKPI_CONFIG_H_

#define LINUXKPI_VERSION		61200

#define CONFIG_64BIT			1
#define CONFIG_ACPI			1
#define CONFIG_APERTURE_HELPERS		1
#define CONFIG_AS_MOVNTDQA		1
#define CONFIG_BACKLIGHT_CLASS_DEVICE	1
#define CONFIG_DMI			1
#define CONFIG_DRM_DISPLAY_DP_TUNNEL	1
#define CONFIG_DRM_EXEC			1
#define CONFIG_DRM_FBDEV_EMULATION	1
#define CONFIG_DRM_FBDEV_OVERALLOC	100
#define CONFIG_DRM_GPUVM		1
#define CONFIG_DRM_MIPI_DSI		1
#define CONFIG_DRM_PANEL_ORIENTATION_QUIRKS 1
#define CONFIG_GPU_BUDDY		1
#define CONFIG_MTRR			1
#define CONFIG_PCI			1
#define CONFIG_PM			1
#define CONFIG_PM_SLEEP			1
#define CONFIG_SMP			1
#define CONFIG_SUSPEND			1
#define CONFIG_VIDEO_CMDLINE		1
#define CONFIG_X86			1
#define CONFIG_X86_64			1
#define CONFIG_X86_PAT			1

#endif /* !_DRMKPI_CONFIG_H_ */
