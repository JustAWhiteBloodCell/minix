/*
 * dirtyfb: set a mode with a dumb buffer, draw in the buffer through mmap(2)
 * and tell the driver with DRM_IOCTL_MODE_DIRTYFB, as the modesetting
 * driver of the X server does with its shadow buffer.
 *
 * First the program calls DRM_IOCTL_MODE_DIRTYFB with no clips (all of the
 * frame), as the X server does to know if the driver needs the ioctl. Then
 * it fills the frame with red and gives all of it as damage. After
 * 2 seconds, it fills a rectangle (100,100)-(300,200) with green and gives
 * only that rectangle as damage. Then it writes "ready" and waits, so that
 * the harness can read the screen: the screen must be red with a green
 * rectangle. A driver that copies the damage to video memory (bochs) must
 * copy the contents that the client wrote before DRM_IOCTL_MODE_DIRTYFB.
 *
 * Usage: dirtyfb [seconds]   (default 20)
 */

#include <sys/mman.h>

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <xf86drm.h>
#include <xf86drmMode.h>

int
main(int argc, char *argv[])
{
	struct drm_mode_create_dumb create;
	struct drm_mode_map_dumb map;
	drmModeRes *res;
	drmModeConnector *conn = NULL;
	drmModeModeInfo *mode;
	drmModeClip clip;
	uint32_t fb, *pixels, x, y;
	int fd, i, seconds;

	seconds = argc > 1 ? atoi(argv[1]) : 20;
	alarm(seconds + 10);
	if ((fd = open("/dev/dri/card0", O_RDWR)) < 0) {
		perror("open /dev/dri/card0");
		return 1;
	}
	if ((res = drmModeGetResources(fd)) == NULL) {
		perror("drmModeGetResources");
		return 1;
	}
	for (i = 0; i < res->count_connectors; i++) {
		conn = drmModeGetConnector(fd, res->connectors[i]);
		if (conn != NULL && conn->connection == DRM_MODE_CONNECTED &&
		    conn->count_modes > 0)
			break;
		drmModeFreeConnector(conn);
		conn = NULL;
	}
	if (conn == NULL) {
		fprintf(stderr, "dirtyfb: no connected connector\n");
		return 1;
	}
	mode = &conn->modes[0];
	for (i = 0; i < conn->count_modes; i++)
		if (conn->modes[i].hdisplay == 1024 &&
		    conn->modes[i].vdisplay == 768)
			mode = &conn->modes[i];

	memset(&create, 0, sizeof(create));
	create.width = mode->hdisplay;
	create.height = mode->vdisplay;
	create.bpp = 32;
	if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) != 0) {
		perror("DRM_IOCTL_MODE_CREATE_DUMB");
		return 1;
	}
	if (drmModeAddFB(fd, create.width, create.height, 24, 32, create.pitch,
	    create.handle, &fb) != 0) {
		perror("drmModeAddFB");
		return 1;
	}
	memset(&map, 0, sizeof(map));
	map.handle = create.handle;
	if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map) != 0) {
		perror("DRM_IOCTL_MODE_MAP_DUMB");
		return 1;
	}
	pixels = mmap(NULL, create.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    map.offset);
	if (pixels == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	if (drmModeSetCrtc(fd, res->crtcs[0], fb, 0, 0, &conn->connector_id, 1,
	    mode) != 0) {
		perror("drmModeSetCrtc");
		return 1;
	}

	/* The modesetting driver of the X server asks with no clips whether
	 * the driver needs DRM_IOCTL_MODE_DIRTYFB: EINVAL and ENOSYS mean no.
	 */
	if ((i = drmModeDirtyFB(fd, fb, NULL, 0)) != 0) {
		fprintf(stderr, "dirtyfb: drmModeDirtyFB with no clips: %s\n",
		    strerror(-i));
		return 1;
	}

	/* All red. */
	for (y = 0; y < create.height; y++)
		for (x = 0; x < create.width; x++)
			pixels[y * (create.pitch / 4) + x] = 0xff0000;
	clip.x1 = 0;
	clip.y1 = 0;
	clip.x2 = create.width;
	clip.y2 = create.height;
	if (drmModeDirtyFB(fd, fb, &clip, 1) != 0) {
		perror("drmModeDirtyFB");
		return 1;
	}
	sleep(2);

	/* A green rectangle. */
	for (y = 100; y < 200; y++)
		for (x = 100; x < 300; x++)
			pixels[y * (create.pitch / 4) + x] = 0x00ff00;
	clip.x1 = 100;
	clip.y1 = 100;
	clip.x2 = 300;
	clip.y2 = 200;
	if (drmModeDirtyFB(fd, fb, &clip, 1) != 0) {
		perror("drmModeDirtyFB");
		return 1;
	}
	printf("ready\n");
	fflush(stdout);
	sleep(seconds);
	return 0;
}
