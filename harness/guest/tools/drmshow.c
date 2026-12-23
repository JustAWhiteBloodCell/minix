/*
 * drmshow: set a mode on a real display and check the page flips. Use it
 * on a real computer to see that a KMS driver (i915) shows a picture and
 * gets the interrupts of the display.
 *
 *   drmshow [-s SECONDS] [-c CONNECTOR] [DEVICE]
 *
 * The program writes a line for each connector: its ID, its type, its
 * state and its first mode. It takes the connector with the ID CONNECTOR,
 * or else the first connected connector, and its first mode (the
 * preferred mode comes first), a CRTC that its encoder can use, and
 * two dumb buffers with colour bars (the second has the bars in reverse
 * order). It sets the mode with the first buffer, then flips between the
 * buffers with page flip events (DRM_MODE_PAGE_FLIP_EVENT): each event
 * comes from the vblank interrupt of the CRTC. It shows the picture for
 * SECONDS (default 5), then removes the frame buffers. DEVICE is
 * /dev/dri/card0 if not given.
 *
 * The program writes a "FAIL:" line for each failure, and exits with 1 if
 * a check fails. Compile it on the node with -I for the directory of
 * drmtest_uapi.h (harness/guest/fbsdkpi).
 */
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/time.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "drmtest_uapi.h"

#define MAX_IDS		32
#define MAX_MODES	64
#define FLIPS		10	/* the page flips of the check */
#define FLIP_WAIT	1	/* seconds for one page flip event */

static int failures;

#define FAIL(...) do {							\
	printf("FAIL: " __VA_ARGS__);					\
	failures++;							\
} while (0)

struct buffer {
	uint32_t	handle;
	uint32_t	fb_id;
	uint32_t	pitch;
	uint64_t	size;
	uint32_t	*pixels;
};

static int
xioctl(int fd, unsigned long req, void *arg, const char *name)
{

	if (ioctl(fd, req, arg) == 0)
		return 0;
	FAIL("%s: %s\n", name, strerror(errno));
	return -1;
}

/* Eight vertical colour bars; 'reverse' gives them in reverse order. */
static void
draw(struct buffer *b, uint32_t w, uint32_t h, int reverse)
{
	static const uint32_t bars[8] = { 0xffffff, 0xffff00, 0x00ffff,
	    0x00ff00, 0xff00ff, 0xff0000, 0x0000ff, 0x000000 };
	uint32_t x, y, i;

	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			i = x * 8 / w;
			b->pixels[y * (b->pitch / 4) + x] =
			    bars[reverse ? 7 - i : i];
		}
}

static int
make_buffer(int fd, struct buffer *b, uint32_t w, uint32_t h)
{
	struct drm_mode_create_dumb cd;
	struct drm_mode_map_dumb md;
	struct drm_mode_fb_cmd2 fb;
	void *p;

	memset(&cd, 0, sizeof(cd));
	cd.width = w;
	cd.height = h;
	cd.bpp = 32;
	if (xioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd, "CREATE_DUMB"))
		return -1;
	b->handle = cd.handle;
	b->pitch = cd.pitch;
	b->size = cd.size;
	memset(&md, 0, sizeof(md));
	md.handle = cd.handle;
	if (xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md, "MAP_DUMB"))
		return -1;
	p = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)md.offset);
	if (p == MAP_FAILED) {
		FAIL("mmap of a dumb buffer: %s\n", strerror(errno));
		return -1;
	}
	b->pixels = p;
	memset(&fb, 0, sizeof(fb));
	fb.width = w;
	fb.height = h;
	fb.pixel_format = DRM_FORMAT_XRGB8888;
	fb.handles[0] = cd.handle;
	fb.pitches[0] = cd.pitch;
	if (xioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb, "ADDFB2"))
		return -1;
	b->fb_id = fb.fb_id;
	return 0;
}

static void
free_buffer(int fd, struct buffer *b)
{
	struct drm_mode_destroy_dumb dd;

	if (b->fb_id != 0)
		xioctl(fd, DRM_IOCTL_MODE_RMFB, &b->fb_id, "RMFB");
	if (b->pixels != NULL)
		munmap(b->pixels, b->size);
	if (b->handle != 0) {
		memset(&dd, 0, sizeof(dd));
		dd.handle = b->handle;
		xioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd, "DESTROY_DUMB");
	}
}

/* Wait for the event of a page flip on 'crtc_id'. */
static int
wait_flip(int fd, uint32_t crtc_id, uint64_t user_data)
{
	struct drm_event_vblank ev;
	struct timeval tv;
	fd_set set;
	ssize_t n;

	FD_ZERO(&set);
	FD_SET(fd, &set);
	tv.tv_sec = FLIP_WAIT;
	tv.tv_usec = 0;
	if (select(fd + 1, &set, NULL, NULL, &tv) != 1) {
		FAIL("no page flip event in %d s\n", FLIP_WAIT);
		return -1;
	}
	n = read(fd, &ev, sizeof(ev));
	if (n != (ssize_t)sizeof(ev) || ev.base.type != DRM_EVENT_FLIP_COMPLETE ||
	    ev.user_data != user_data || ev.crtc_id != crtc_id) {
		FAIL("page flip event: %zd bytes, type %u, data %ju, CRTC %u\n",
		    n, ev.base.type, (uintmax_t)ev.user_data, ev.crtc_id);
		return -1;
	}
	return 0;
}

/* The name of a connector type (DRM_MODE_CONNECTOR_*). */
static const char *
connector_type(uint32_t type)
{
	static const char *names[] = { "Unknown", "VGA", "DVI-I", "DVI-D",
	    "DVI-A", "Composite", "S-Video", "LVDS", "Component", "DIN",
	    "DP", "HDMI-A", "HDMI-B", "TV", "eDP", "Virtual" };

	return type < sizeof(names) / sizeof(names[0]) ? names[type] : "?";
}

/*
 * The connector WANT (or the first connected connector if WANT is 0), its
 * first mode and a CRTC for it.
 */
static int
find_output(int fd, uint32_t want, uint32_t *conn_id,
    struct drm_mode_modeinfo *mode, uint32_t *crtc_id)
{
	int found = 0;
	struct drm_mode_card_res res;
	struct drm_mode_get_connector conn;
	struct drm_mode_get_encoder enc;
	struct drm_mode_modeinfo modes[MAX_MODES];
	uint32_t crtcs[MAX_IDS], conns[MAX_IDS], encs[MAX_IDS];
	uint32_t i, j, k;

	memset(&res, 0, sizeof(res));
	res.crtc_id_ptr = (uintptr_t)crtcs;
	res.connector_id_ptr = (uintptr_t)conns;
	res.encoder_id_ptr = (uintptr_t)encs;
	res.count_crtcs = res.count_connectors = res.count_encoders = MAX_IDS;
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res, "GETRESOURCES"))
		return -1;
	for (i = 0; i < res.count_connectors && i < MAX_IDS; i++) {
		/* A call with no mode buffer probes the modes. */
		memset(&conn, 0, sizeof(conn));
		conn.connector_id = conns[i];
		if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn,
		    "GETCONNECTOR"))
			continue;
		memset(&conn, 0, sizeof(conn));
		conn.connector_id = conns[i];
		conn.modes_ptr = (uintptr_t)modes;
		conn.count_modes = MAX_MODES;
		conn.encoders_ptr = (uintptr_t)encs;
		conn.count_encoders = MAX_IDS;
		if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn,
		    "GETCONNECTOR"))
			continue;
		printf("connector %u: %s-%u, %s", conns[i],
		    connector_type(conn.connector_type),
		    conn.connector_type_id,
		    conn.connection == DRM_MODE_CONNECTED ? "connected" :
		    "not connected");
		if (conn.count_modes > 0)
			printf(", %u modes, first %s %u Hz", conn.count_modes,
			    modes[0].name, modes[0].vrefresh);
		printf("\n");
		if (found || (want != 0 && conns[i] != want) ||
		    conn.connection != DRM_MODE_CONNECTED ||
		    conn.count_modes == 0)
			continue;
		for (j = 0; j < conn.count_encoders && j < MAX_IDS; j++) {
			memset(&enc, 0, sizeof(enc));
			enc.encoder_id = encs[j];
			if (xioctl(fd, DRM_IOCTL_MODE_GETENCODER, &enc,
			    "GETENCODER"))
				continue;
			for (k = 0; k < res.count_crtcs && k < MAX_IDS; k++)
				if (!found &&
				    (enc.possible_crtcs & (1U << k))) {
					*conn_id = conns[i];
					*mode = modes[0];
					*crtc_id = crtcs[k];
					found = 1;
				}
		}
	}
	if (found)
		return 0;
	FAIL("no connected connector with a mode and a CRTC\n");
	return -1;
}

int
main(int argc, char **argv)
{
	struct drm_mode_modeinfo mode;
	struct drm_mode_crtc crtc;
	struct drm_mode_crtc_page_flip flip;
	struct buffer b[2];
	struct timeval t0, t1;
	uint32_t conn_id, crtc_id, w, h, want = 0;
	const char *path = "/dev/dri/card0";
	int c, fd, i, seconds = 5;
	double ms;

	/* Each line goes out at once, also if the program stops. */
	setvbuf(stdout, NULL, _IOLBF, 0);
	while ((c = getopt(argc, argv, "c:s:")) != -1)
		switch (c) {
		case 'c':
			want = strtoul(optarg, NULL, 10);
			break;
		case 's':
			seconds = atoi(optarg);
			break;
		default:
			fprintf(stderr, "usage: drmshow [-s SECONDS] "
			    "[-c CONNECTOR] [DEVICE]\n");
			return 2;
		}
	if (optind < argc)
		path = argv[optind];
	alarm(60 + seconds);
	if ((fd = open(path, O_RDWR)) < 0) {
		printf("FAIL: %s: %s\n", path, strerror(errno));
		return 1;
	}
	memset(b, 0, sizeof(b));
	if (find_output(fd, want, &conn_id, &mode, &crtc_id) != 0)
		return 1;
	w = mode.hdisplay;
	h = mode.vdisplay;
	printf("connector %u, CRTC %u, mode %s %u Hz\n", conn_id, crtc_id,
	    mode.name, mode.vrefresh);
	for (i = 0; i < 2; i++) {
		if (make_buffer(fd, &b[i], w, h) != 0)
			goto out;
		draw(&b[i], w, h, i);
	}

	memset(&crtc, 0, sizeof(crtc));
	crtc.crtc_id = crtc_id;
	crtc.fb_id = b[0].fb_id;
	crtc.set_connectors_ptr = (uintptr_t)&conn_id;
	crtc.count_connectors = 1;
	crtc.mode = mode;
	crtc.mode_valid = 1;
	if (xioctl(fd, DRM_IOCTL_MODE_SETCRTC, &crtc, "SETCRTC"))
		goto out;
	memset(&crtc, 0, sizeof(crtc));
	crtc.crtc_id = crtc_id;
	if (xioctl(fd, DRM_IOCTL_MODE_GETCRTC, &crtc, "GETCRTC") == 0 &&
	    (crtc.mode_valid != 1 || crtc.fb_id != b[0].fb_id))
		FAIL("GETCRTC gives frame buffer %u, not %u\n", crtc.fb_id,
		    b[0].fb_id);

	/* The page flips: each event needs a vblank interrupt. */
	gettimeofday(&t0, NULL);
	for (i = 1; i <= FLIPS; i++) {
		memset(&flip, 0, sizeof(flip));
		flip.crtc_id = crtc_id;
		flip.fb_id = b[i % 2].fb_id;
		flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
		flip.user_data = i;
		if (xioctl(fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip, "PAGE_FLIP") ||
		    wait_flip(fd, crtc_id, i) != 0)
			break;
	}
	gettimeofday(&t1, NULL);
	if (i > FLIPS) {
		ms = (t1.tv_sec - t0.tv_sec) * 1000.0 +
		    (t1.tv_usec - t0.tv_usec) / 1000.0;
		printf("%d page flips in %.0f ms (%.1f ms each)\n", FLIPS, ms,
		    ms / FLIPS);
	}
	sleep(seconds);

out:
	/* RMFB of the frame buffer in use disables the CRTC. */
	free_buffer(fd, &b[0]);
	free_buffer(fd, &b[1]);
	close(fd);
	printf("%d failures\n", failures);
	return failures != 0;
}
