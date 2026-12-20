/*
 * drminfo: show the DRM driver of a card, its KMS resources and its
 * connectors with their modes. Use it on a real computer to see what the
 * DRM driver found.
 *
 *   drminfo [DEVICE]
 *
 * DEVICE is /dev/dri/card0 if not given. Compile it on the node with
 * -I for the directory of drmtest_uapi.h (harness/guest/fbsdkpi).
 */
#include <sys/ioctl.h>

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

static const char *
connector_type(uint32_t type)
{
	static const char *names[] = { "Unknown", "VGA", "DVI-I", "DVI-D",
	    "DVI-A", "Composite", "S-video", "LVDS", "Component", "DIN",
	    "DP", "HDMI-A", "HDMI-B", "TV", "eDP", "Virtual", "DSI", "DPI" };

	return type < sizeof(names) / sizeof(names[0]) ? names[type] : "?";
}

static const char *
connection(uint32_t status)
{
	switch (status) {
	case 1:		return "connected";
	case 2:		return "disconnected";
	default:	return "unknown";
	}
}

static void
show_connector(int fd, uint32_t id)
{
	struct drm_mode_get_connector conn;
	struct drm_mode_modeinfo modes[MAX_MODES];
	uint32_t i, n;

	memset(&conn, 0, sizeof(conn));
	conn.connector_id = id;
	if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) != 0) {
		printf("connector %u: GETCONNECTOR: %s\n", id, strerror(errno));
		return;
	}
	n = conn.count_modes < MAX_MODES ? conn.count_modes : MAX_MODES;
	memset(&conn, 0, sizeof(conn));
	conn.connector_id = id;
	conn.count_modes = n;
	conn.modes_ptr = (uint64_t)(uintptr_t)modes;
	if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) != 0) {
		printf("connector %u: GETCONNECTOR: %s\n", id, strerror(errno));
		return;
	}
	if (conn.count_modes < n)
		n = conn.count_modes;
	printf("connector %u: %s-%u %s, %u x %u mm, %u modes\n", id,
	    connector_type(conn.connector_type), conn.connector_type_id,
	    connection(conn.connection), conn.mm_width, conn.mm_height,
	    conn.count_modes);
	for (i = 0; i < n && i < 4; i++)
		printf("  %s %u Hz, clock %u kHz\n", modes[i].name,
		    modes[i].vrefresh, modes[i].clock);
}

int
main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : "/dev/dri/card0";
	struct drm_mode_card_res res;
	struct drm_version ver;
	uint32_t crtcs[MAX_IDS], conns[MAX_IDS], encs[MAX_IDS], fbs[MAX_IDS];
	char name[64], date[64], desc[128];
	uint32_t i;
	int fd;

	alarm(30);
	if ((fd = open(path, O_RDWR)) < 0) {
		printf("%s: %s\n", path, strerror(errno));
		return 1;
	}

	memset(&ver, 0, sizeof(ver));
	ver.name = name;
	ver.name_len = sizeof(name) - 1;
	ver.date = date;
	ver.date_len = sizeof(date) - 1;
	ver.desc = desc;
	ver.desc_len = sizeof(desc) - 1;
	if (ioctl(fd, DRM_IOCTL_VERSION, &ver) != 0) {
		printf("VERSION: %s\n", strerror(errno));
		return 1;
	}
	name[ver.name_len < sizeof(name) ? ver.name_len : sizeof(name) - 1] = 0;
	date[ver.date_len < sizeof(date) ? ver.date_len : sizeof(date) - 1] = 0;
	desc[ver.desc_len < sizeof(desc) ? ver.desc_len : sizeof(desc) - 1] = 0;
	printf("driver %s %d.%d.%d (%s): %s\n", name, ver.version_major,
	    ver.version_minor, ver.version_patchlevel, date, desc);

	memset(&res, 0, sizeof(res));
	if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) {
		printf("GETRESOURCES: %s\n", strerror(errno));
		return 1;
	}
	if (res.count_crtcs > MAX_IDS || res.count_connectors > MAX_IDS ||
	    res.count_encoders > MAX_IDS || res.count_fbs > MAX_IDS) {
		printf("GETRESOURCES: too many objects\n");
		return 1;
	}
	res.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs;
	res.connector_id_ptr = (uint64_t)(uintptr_t)conns;
	res.encoder_id_ptr = (uint64_t)(uintptr_t)encs;
	res.fb_id_ptr = (uint64_t)(uintptr_t)fbs;
	if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) {
		printf("GETRESOURCES: %s\n", strerror(errno));
		return 1;
	}
	printf("%u CRTCs, %u encoders, %u connectors, %u frame buffers; "
	    "size %ux%u to %ux%u\n", res.count_crtcs, res.count_encoders,
	    res.count_connectors, res.count_fbs, res.min_width,
	    res.min_height, res.max_width, res.max_height);
	for (i = 0; i < res.count_connectors; i++)
		show_connector(fd, conns[i]);

	close(fd);
	return 0;
}
