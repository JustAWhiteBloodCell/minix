/*
 * The part of the DRM interface (the Linux uapi headers drm.h, drm_mode.h
 * and drm_fourcc.h) that drmtest.c and the tools drminfo.c and drmshow.c
 * use. The base system has no DRM
 * headers for programs: libdrm gives them.
 */
#ifndef DRMTEST_UAPI_H
#define DRMTEST_UAPI_H

#include <sys/types.h>
#include <sys/ioccom.h>
#include <fcntl.h>
#include <stdint.h>

struct drm_version {
	int		version_major;
	int		version_minor;
	int		version_patchlevel;
	size_t		name_len;
	char		*name;
	size_t		date_len;
	char		*date;
	size_t		desc_len;
	char		*desc;
};

/* The PCI information of a device (OpenBSD, DragonFly, MINIX-CS). */
struct drm_pciinfo {
	uint16_t	domain;
	uint8_t		bus;
	uint8_t		dev;
	uint8_t		func;
	uint16_t	vendor_id;
	uint16_t	device_id;
	uint16_t	subvendor_id;
	uint16_t	subdevice_id;
	uint8_t		revision_id;
};

/* PRIME: DRM_CLOEXEC and DRM_RDWR are the open(2) flags of the program. */
struct drm_prime_handle {
	uint32_t	handle;
	uint32_t	flags;
	int32_t		fd;
};

/* dma-buf: a sync_file of the fences of the buffer. */
struct dma_buf_export_sync_file {
	uint32_t	flags;
	int32_t		fd;
};

#define DMA_BUF_SYNC_READ	(1 << 0)
#define DMA_BUF_SYNC_WRITE	(2 << 0)
#define DMA_BUF_SYNC_RW		(DMA_BUF_SYNC_READ | DMA_BUF_SYNC_WRITE)
#define DMA_BUF_IOCTL_EXPORT_SYNC_FILE \
	_IOWR('b', 2, struct dma_buf_export_sync_file)

#define DRM_CLOEXEC	O_CLOEXEC
#define DRM_RDWR	O_RDWR

struct drm_get_cap {
	uint64_t	capability;
	uint64_t	value;
};

#define DRM_DISPLAY_MODE_LEN	32

struct drm_mode_modeinfo {
	uint32_t	clock;
	uint16_t	hdisplay, hsync_start, hsync_end, htotal, hskew;
	uint16_t	vdisplay, vsync_start, vsync_end, vtotal, vscan;
	uint32_t	vrefresh;
	uint32_t	flags;
	uint32_t	type;
	char		name[DRM_DISPLAY_MODE_LEN];
};

struct drm_mode_card_res {
	uint64_t	fb_id_ptr;
	uint64_t	crtc_id_ptr;
	uint64_t	connector_id_ptr;
	uint64_t	encoder_id_ptr;
	uint32_t	count_fbs;
	uint32_t	count_crtcs;
	uint32_t	count_connectors;
	uint32_t	count_encoders;
	uint32_t	min_width;
	uint32_t	max_width;
	uint32_t	min_height;
	uint32_t	max_height;
};

struct drm_mode_crtc {
	uint64_t	set_connectors_ptr;
	uint32_t	count_connectors;
	uint32_t	crtc_id;
	uint32_t	fb_id;
	uint32_t	x;
	uint32_t	y;
	uint32_t	gamma_size;
	uint32_t	mode_valid;
	struct drm_mode_modeinfo mode;
};

struct drm_mode_get_connector {
	uint64_t	encoders_ptr;
	uint64_t	modes_ptr;
	uint64_t	props_ptr;
	uint64_t	prop_values_ptr;
	uint32_t	count_modes;
	uint32_t	count_props;
	uint32_t	count_encoders;
	uint32_t	encoder_id;
	uint32_t	connector_id;
	uint32_t	connector_type;
	uint32_t	connector_type_id;
	uint32_t	connection;
	uint32_t	mm_width;
	uint32_t	mm_height;
	uint32_t	subpixel;
	uint32_t	pad;
};

struct drm_mode_fb_cmd2 {
	uint32_t	fb_id;
	uint32_t	width;
	uint32_t	height;
	uint32_t	pixel_format;
	uint32_t	flags;
	uint32_t	handles[4];
	uint32_t	pitches[4];
	uint32_t	offsets[4];
	uint64_t	modifier[4];
};

struct drm_mode_create_dumb {
	uint32_t	height;
	uint32_t	width;
	uint32_t	bpp;
	uint32_t	flags;
	uint32_t	handle;
	uint32_t	pitch;
	uint64_t	size;
};

struct drm_mode_map_dumb {
	uint32_t	handle;
	uint32_t	pad;
	uint64_t	offset;
};

struct drm_mode_destroy_dumb {
	uint32_t	handle;
};

struct drm_mode_get_encoder {
	uint32_t	encoder_id;
	uint32_t	encoder_type;
	uint32_t	crtc_id;
	uint32_t	possible_crtcs;
	uint32_t	possible_clones;
};

struct drm_mode_crtc_page_flip {
	uint32_t	crtc_id;
	uint32_t	fb_id;
	uint32_t	flags;
	uint32_t	reserved;
	uint64_t	user_data;
};

/* An event that read(2) of the device gives. */
struct drm_event {
	uint32_t	type;
	uint32_t	length;
};

struct drm_event_vblank {
	struct drm_event base;
	uint64_t	user_data;
	uint32_t	tv_sec;
	uint32_t	tv_usec;
	uint32_t	sequence;
	uint32_t	crtc_id;
};

#define DRM_EVENT_FLIP_COMPLETE	0x02
#define DRM_MODE_PAGE_FLIP_EVENT 0x01

#define DRM_CAP_DUMB_BUFFER	0x1
#define DRM_MODE_TYPE_PREFERRED	(1 << 3)
#define DRM_MODE_CONNECTED	1
#define DRM_MODE_CONNECTOR_VIRTUAL 15

#define DRM_FORMAT_XRGB8888	((uint32_t)'X' | ((uint32_t)'R' << 8) | \
				 ((uint32_t)'2' << 16) | ((uint32_t)'4' << 24))

#define DRM_IOCTL_BASE		'd'
#define DRM_IOWR(nr, type)	_IOWR(DRM_IOCTL_BASE, nr, type)
#define DRM_IOR(nr, type)	_IOR(DRM_IOCTL_BASE, nr, type)

#define DRM_IOCTL_VERSION		DRM_IOWR(0x00, struct drm_version)
#define DRM_IOCTL_GET_CAP		DRM_IOWR(0x0c, struct drm_get_cap)
#define DRM_IOCTL_GET_PCIINFO		DRM_IOR(0x15, struct drm_pciinfo)
#define DRM_IOCTL_PRIME_HANDLE_TO_FD	DRM_IOWR(0x2d, struct drm_prime_handle)
#define DRM_IOCTL_PRIME_FD_TO_HANDLE	DRM_IOWR(0x2e, struct drm_prime_handle)
#define DRM_IOCTL_MODE_GETRESOURCES	DRM_IOWR(0xA0, struct drm_mode_card_res)
#define DRM_IOCTL_MODE_GETCRTC		DRM_IOWR(0xA1, struct drm_mode_crtc)
#define DRM_IOCTL_MODE_SETCRTC		DRM_IOWR(0xA2, struct drm_mode_crtc)
#define DRM_IOCTL_MODE_GETENCODER	DRM_IOWR(0xA6, struct drm_mode_get_encoder)
#define DRM_IOCTL_MODE_GETCONNECTOR	DRM_IOWR(0xA7, struct drm_mode_get_connector)
#define DRM_IOCTL_MODE_RMFB		DRM_IOWR(0xAF, unsigned int)
#define DRM_IOCTL_MODE_PAGE_FLIP	DRM_IOWR(0xB0, struct drm_mode_crtc_page_flip)
#define DRM_IOCTL_MODE_CREATE_DUMB	DRM_IOWR(0xB2, struct drm_mode_create_dumb)
#define DRM_IOCTL_MODE_MAP_DUMB		DRM_IOWR(0xB3, struct drm_mode_map_dumb)
#define DRM_IOCTL_MODE_DESTROY_DUMB	DRM_IOWR(0xB4, struct drm_mode_destroy_dumb)
#define DRM_IOCTL_MODE_ADDFB2		DRM_IOWR(0xB8, struct drm_mode_fb_cmd2)

#endif /* DRMTEST_UAPI_H */
