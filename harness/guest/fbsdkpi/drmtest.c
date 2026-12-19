/*
 * Checks of a DRM device of the DRM core of drm-kmod (libdrmkpi) in a
 * driver process: the device of drmtest_drv.c at /dev/dri/card0
 * (drmtest.sh starts the service).
 *
 * - DRM_IOCTL_VERSION gives the name of the driver, DRM_IOCTL_GET_CAP
 *   gives dumb buffers.
 * - KMS: the resources (one CRTC, one encoder, one connector), the
 *   connector is connected and has the preferred mode 1024x768.
 * - A dumb buffer: create, map (the fake offset of GEM), mmap(2), write,
 *   munmap(2); a second mmap(2) gives the same data (the shmem pages of
 *   the GEM object).
 * - A frame buffer (ADDFB2) and a mode set (SETCRTC): GETCRTC gives the
 *   mode and the frame buffer. drmtest.sh checks that the commit reached
 *   the driver.
 *
 * The program writes a "FAIL:" line for each failure and exits with 1 if a
 * check fails.
 */
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "drmtest_uapi.h"

#define W	1024
#define H	768

static int failures;

#define FAIL(...) do {						\
	printf("FAIL: " __VA_ARGS__);				\
	failures++;						\
} while (0)

static int
xioctl(int fd, unsigned long req, void *arg, const char *name)
{

	if (ioctl(fd, req, arg) == 0)
		return 0;
	FAIL("%s: %s\n", name, strerror(errno));
	return -1;
}

static uint32_t
pattern(size_t i)
{

	return (uint32_t)(i * 2654435761u) ^ 0x5a5a0000u;
}

int
main(void)
{
	struct drm_version v;
	struct drm_get_cap cap;
	struct drm_mode_card_res res;
	struct drm_mode_get_connector conn;
	struct drm_mode_modeinfo modes[64], *mode = NULL;
	struct drm_mode_create_dumb cd;
	struct drm_mode_map_dumb md;
	struct drm_mode_destroy_dumb dd;
	struct drm_mode_fb_cmd2 fb;
	struct drm_mode_crtc crtc;
	uint32_t crtc_id, conn_id, enc_id;
	uint32_t *p;
	char name[64];
	size_t i, n;
	int fd;
	unsigned int k;

	alarm(60);
	if ((fd = open("/dev/dri/card0", O_RDWR)) < 0) {
		printf("FAIL: open /dev/dri/card0: %s\n", strerror(errno));
		return 1;
	}

	memset(&v, 0, sizeof(v));
	memset(name, 0, sizeof(name));
	v.name = name;
	v.name_len = sizeof(name) - 1;
	if (xioctl(fd, DRM_IOCTL_VERSION, &v, "DRM_IOCTL_VERSION") == 0 &&
	    (strcmp(name, "drmtest") != 0 || v.version_major != 1))
		FAIL("DRM_IOCTL_VERSION gives \"%s\" %d.%d\n", name,
		    v.version_major, v.version_minor);

	memset(&cap, 0, sizeof(cap));
	cap.capability = DRM_CAP_DUMB_BUFFER;
	if (xioctl(fd, DRM_IOCTL_GET_CAP, &cap, "DRM_IOCTL_GET_CAP") == 0 &&
	    cap.value != 1)
		FAIL("no dumb buffers (%ju)\n", (uintmax_t)cap.value);

	/* The resources: the counts, then the identifiers. */
	memset(&res, 0, sizeof(res));
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res, "GETRESOURCES"))
		return 1;
	if (res.count_crtcs != 1 || res.count_connectors != 1 ||
	    res.count_encoders != 1) {
		FAIL("GETRESOURCES gives %u CRTCs, %u connectors, %u "
		    "encoders\n", res.count_crtcs, res.count_connectors,
		    res.count_encoders);
		return 1;
	}
	res.count_fbs = 0;
	res.crtc_id_ptr = (uintptr_t)&crtc_id;
	res.connector_id_ptr = (uintptr_t)&conn_id;
	res.encoder_id_ptr = (uintptr_t)&enc_id;
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res, "GETRESOURCES"))
		return 1;

	/* The connector: the first call probes the modes. */
	memset(&conn, 0, sizeof(conn));
	conn.connector_id = conn_id;
	if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn, "GETCONNECTOR"))
		return 1;
	if (conn.connection != DRM_MODE_CONNECTED ||
	    conn.connector_type != DRM_MODE_CONNECTOR_VIRTUAL ||
	    conn.count_modes == 0 || conn.count_modes > 64) {
		FAIL("the connector: connection %u, type %u, %u modes\n",
		    conn.connection, conn.connector_type, conn.count_modes);
		return 1;
	}
	n = conn.count_modes;
	memset(&conn, 0, sizeof(conn));
	conn.connector_id = conn_id;
	conn.count_modes = n;
	conn.modes_ptr = (uintptr_t)modes;
	if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn, "GETCONNECTOR"))
		return 1;
	for (i = 0; i < n; i++)
		if ((modes[i].type & DRM_MODE_TYPE_PREFERRED) != 0)
			mode = &modes[i];
	if (mode == NULL || mode->hdisplay != W || mode->vdisplay != H) {
		FAIL("the preferred mode is not %dx%d\n", W, H);
		return 1;
	}

	/* A dumb buffer for the mode. */
	memset(&cd, 0, sizeof(cd));
	cd.width = W;
	cd.height = H;
	cd.bpp = 32;
	if (xioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd, "CREATE_DUMB"))
		return 1;
	if (cd.pitch < W * 4 || cd.size < (uint64_t)cd.pitch * H)
		FAIL("CREATE_DUMB gives pitch %u, size %ju\n", cd.pitch,
		    (uintmax_t)cd.size);
	memset(&md, 0, sizeof(md));
	md.handle = cd.handle;
	if (xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md, "MAP_DUMB"))
		return 1;

	/* Write the buffer through one mapping, read it through another. */
	n = cd.size / sizeof(uint32_t);
	for (k = 0; k < 2; k++) {
		p = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED,
		    fd, (off_t)md.offset);
		if (p == MAP_FAILED) {
			FAIL("mmap %u of the dumb buffer: %s\n", k,
			    strerror(errno));
			return 1;
		}
		for (i = 0; i < n; i++) {
			if (k == 0)
				p[i] = pattern(i);
			else if (p[i] != pattern(i)) {
				FAIL("word %zu of the buffer is 0x%x, not "
				    "0x%x\n", i, p[i], pattern(i));
				break;
			}
		}
		munmap(p, cd.size);
	}

	/* A frame buffer and a mode set. */
	memset(&fb, 0, sizeof(fb));
	fb.width = W;
	fb.height = H;
	fb.pixel_format = DRM_FORMAT_XRGB8888;
	fb.handles[0] = cd.handle;
	fb.pitches[0] = cd.pitch;
	if (xioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb, "ADDFB2"))
		return 1;
	memset(&crtc, 0, sizeof(crtc));
	crtc.crtc_id = crtc_id;
	crtc.fb_id = fb.fb_id;
	crtc.set_connectors_ptr = (uintptr_t)&conn_id;
	crtc.count_connectors = 1;
	crtc.mode = *mode;
	crtc.mode_valid = 1;
	if (xioctl(fd, DRM_IOCTL_MODE_SETCRTC, &crtc, "SETCRTC") == 0) {
		memset(&crtc, 0, sizeof(crtc));
		crtc.crtc_id = crtc_id;
		if (xioctl(fd, DRM_IOCTL_MODE_GETCRTC, &crtc, "GETCRTC") == 0 &&
		    (crtc.mode_valid != 1 || crtc.fb_id != fb.fb_id ||
		    crtc.mode.hdisplay != W || crtc.mode.vdisplay != H))
			FAIL("GETCRTC gives frame buffer %u (not %u), mode "
			    "%ux%u\n", crtc.fb_id, fb.fb_id,
			    crtc.mode.hdisplay, crtc.mode.vdisplay);
	}

	/* RMFB of the frame buffer in use disables the CRTC. */
	xioctl(fd, DRM_IOCTL_MODE_RMFB, &fb.fb_id, "RMFB");
	memset(&dd, 0, sizeof(dd));
	dd.handle = cd.handle;
	xioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd, "DESTROY_DUMB");
	close(fd);

	if (failures == 0)
		printf("ok: DRM device, KMS, dumb buffer with mmap, mode set\n");
	return failures != 0;
}
