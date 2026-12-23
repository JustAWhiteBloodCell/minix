/*
 * Checks of a DRM device of the DRM core of drm-kmod (libdrmkpi) in a
 * driver process: the device of drmtest_drv.c at /dev/dri/card0
 * (drmtest.sh starts the service).
 *
 * - DRM_IOCTL_VERSION gives the name of the driver, DRM_IOCTL_GET_CAP
 *   gives dumb buffers.
 * - DRM_IOCTL_GET_PCIINFO (of OpenBSD, which libdrm uses for
 *   drmGetDevice2()) gives the PCI IDs of the edu device and the address
 *   that /proc/pci gives for it. The DRM core of drm-kmod does not have
 *   this ioctl: libdrmkpi does it (drm_minix.c). Without it, Mesa and the
 *   X server cannot find the PCI device of a DRM device.
 * - KMS: the resources (one CRTC, one encoder, one connector), the
 *   connector is connected and has the preferred mode 1024x768.
 * - A dumb buffer: create, map (the fake offset of GEM), mmap(2), write,
 *   munmap(2); a second mmap(2) gives the same data (the shmem pages of
 *   the GEM object).
 * - PRIME: the dumb buffer as a dma-buf descriptor (with DRM_CLOEXEC of
 *   MINIX-CS), a file of the DRM major; the import in the same open file
 *   gives the same handle, the import of a pipe fails. A child process
 *   imports the descriptor in its own open file, maps the buffer, reads
 *   the data of the parent and writes; the parent reads the write. The
 *   buffer stays after the close of the descriptor.
 * - A frame buffer (ADDFB2) and a mode set (SETCRTC): GETCRTC gives the
 *   mode and the frame buffer. drmtest.sh checks that the commit reached
 *   the driver.
 *
 * The program writes a "FAIL:" line for each failure and exits with 1 if a
 * check fails.
 */
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>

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

/* Map the buffer of the handle. Give the address, or NULL. */
static uint32_t *
map_handle(int fd, uint32_t handle, size_t size, const char *who)
{
	struct drm_mode_map_dumb md;
	void *p;

	memset(&md, 0, sizeof(md));
	md.handle = handle;
	if (xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md, "MAP_DUMB"))
		return NULL;
	p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)md.offset);
	if (p == MAP_FAILED) {
		FAIL("%s: mmap: %s\n", who, strerror(errno));
		return NULL;
	}
	return p;
}

/* The child: import the dma-buf descriptor in a new open file of the
 * device, check the data of the parent, and write the first word.
 */
static int
prime_child(int pfd, size_t size)
{
	struct drm_prime_handle ph;
	uint32_t *p;
	size_t i;
	int fd;

	alarm(10);
	if ((fd = open("/dev/dri/card0", O_RDWR)) < 0) {
		FAIL("child: open: %s\n", strerror(errno));
		return 1;
	}
	memset(&ph, 0, sizeof(ph));
	ph.fd = pfd;
	if (xioctl(fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &ph,
	    "child: PRIME_FD_TO_HANDLE"))
		return 1;
	if ((p = map_handle(fd, ph.handle, size, "child")) == NULL)
		return 1;
	for (i = 0; i < size / sizeof(uint32_t); i++)
		if (p[i] != pattern(i)) {
			FAIL("child: word %zu of the dma-buf is 0x%x, not "
			    "0x%x\n", i, p[i], pattern(i));
			break;
		}
	p[0] = 0xc0ffee;
	munmap(p, size);
	close(fd);
	return failures != 0;
}

/* PRIME checks of the dumb buffer 'handle' of the open file 'fd'. */
/*
 * select(2) on a descriptor without a wait: 'want' tells the expected
 * read and write events. An exception event is an error of the poll.
 */
static void
poll_check(int pfd, int want_rd, int want_wr, const char *what)
{
	fd_set rd, wr, ex;
	struct timeval tv = { 0, 0 };
	int n;

	FD_ZERO(&rd);
	FD_ZERO(&wr);
	FD_ZERO(&ex);
	FD_SET(pfd, &rd);
	FD_SET(pfd, &wr);
	FD_SET(pfd, &ex);
	if ((n = select(pfd + 1, &rd, &wr, &ex, &tv)) < 0) {
		FAIL("select of %s: %s\n", what, strerror(errno));
		return;
	}
	if (FD_ISSET(pfd, &ex))
		FAIL("select of %s: an exception (the poll gave an error)\n",
		    what);
	if (!!FD_ISSET(pfd, &rd) != want_rd)
		FAIL("select of %s: readable %d, not %d\n", what,
		    !!FD_ISSET(pfd, &rd), want_rd);
	if (!!FD_ISSET(pfd, &wr) != want_wr)
		FAIL("select of %s: writable %d, not %d\n", what,
		    !!FD_ISSET(pfd, &wr), want_wr);
}

/*
 * The fences of a dma-buf: the buffer has no GPU work, thus the dma-buf is
 * readable and writable, and its sync_file has signaled (readable).
 */
static void
fence_check(int pfd)
{
	struct dma_buf_export_sync_file es;

	poll_check(pfd, 1, 1, "a dma-buf without fences");
	memset(&es, 0, sizeof(es));
	es.flags = DMA_BUF_SYNC_RW;
	es.fd = -1;
	if (ioctl(pfd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &es) != 0) {
		FAIL("DMA_BUF_IOCTL_EXPORT_SYNC_FILE: %s\n", strerror(errno));
		return;
	}
	if (es.fd < 0) {
		FAIL("DMA_BUF_IOCTL_EXPORT_SYNC_FILE gives fd %d\n", es.fd);
		return;
	}
	poll_check(es.fd, 1, 0, "a sync_file that has signaled");
	close(es.fd);
}

static void
prime_check(int fd, uint32_t handle, size_t size)
{
	struct drm_prime_handle ph;
	struct stat st, dst;
	uint32_t *p;
	int pfd, pipefd[2], status;
	pid_t pid;

	memset(&ph, 0, sizeof(ph));
	ph.handle = handle;
	ph.flags = DRM_CLOEXEC | DRM_RDWR;
	if (xioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph,
	    "PRIME_HANDLE_TO_FD"))
		return;
	pfd = ph.fd;
	if (fcntl(pfd, F_GETFD) != FD_CLOEXEC)
		FAIL("the dma-buf descriptor has no close-on-exec flag\n");
	if (fstat(pfd, &st) != 0 || fstat(fd, &dst) != 0)
		FAIL("fstat: %s\n", strerror(errno));
	else if (!S_ISCHR(st.st_mode) ||
	    major(st.st_rdev) != major(dst.st_rdev))
		FAIL("the dma-buf descriptor is not a file of the DRM major\n");

	memset(&ph, 0, sizeof(ph));
	ph.fd = pfd;
	if (xioctl(fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &ph,
	    "PRIME_FD_TO_HANDLE") == 0 && ph.handle != handle)
		FAIL("the import gives handle %u, not %u\n", ph.handle,
		    handle);

	if (pipe(pipefd) == 0) {
		memset(&ph, 0, sizeof(ph));
		ph.fd = pipefd[0];
		if (ioctl(fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &ph) == 0)
			FAIL("the import of a pipe gives handle %u\n",
			    ph.handle);
		close(pipefd[0]);
		close(pipefd[1]);
	}

	fence_check(pfd);

	fflush(stdout);
	if ((pid = fork()) == 0) {
		/* The child counts only its own failures. */
		failures = 0;
		_exit(prime_child(pfd, size));
	}
	alarm(20);
	if (pid < 0 || waitpid(pid, &status, 0) != pid ||
	    !WIFEXITED(status) || WEXITSTATUS(status) != 0)
		FAIL("the child of the PRIME check failed\n");
	alarm(0);
	close(pfd);

	/* The write of the child, after the close of the descriptor. */
	if ((p = map_handle(fd, handle, size, "parent")) != NULL) {
		if (p[0] != 0xc0ffee)
			FAIL("word 0 of the buffer is 0x%x, not the write of "
			    "the child\n", p[0]);
		p[0] = pattern(0);
		munmap(p, size);
	}
}

/*
 * DRM_IOCTL_GET_PCIINFO gives the edu device of QEMU (1234:11e8, revision
 * 0x10) and the address of its line in /proc/pci
 * ("domain.bus.dev.func classes VENDOR:DEVICE:...").
 */
static void
pciinfo_check(int fd)
{
	struct drm_pciinfo pi;
	char line[256], want[32];
	FILE *f;
	int found = 0;

	memset(&pi, 0, sizeof(pi));
	if (xioctl(fd, DRM_IOCTL_GET_PCIINFO, &pi, "DRM_IOCTL_GET_PCIINFO"))
		return;
	if (pi.vendor_id != 0x1234 || pi.device_id != 0x11e8 ||
	    pi.revision_id != 0x10)
		FAIL("GET_PCIINFO gives %04x:%04x revision %02x, not the edu "
		    "device 1234:11e8 revision 10\n", pi.vendor_id,
		    pi.device_id, pi.revision_id);
	snprintf(want, sizeof(want), "%u.%u.%u.%u ", pi.domain, pi.bus, pi.dev,
	    pi.func);
	if ((f = fopen("/proc/pci", "r")) == NULL) {
		FAIL("open /proc/pci: %s\n", strerror(errno));
		return;
	}
	while (fgets(line, sizeof(line), f) != NULL)
		if (strncmp(line, want, strlen(want)) == 0 &&
		    strstr(line, " 1234:11E8:") != NULL)
			found = 1;
	fclose(f);
	if (!found)
		FAIL("GET_PCIINFO gives the address %s, /proc/pci has no edu "
		    "device there\n", want);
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

	pciinfo_check(fd);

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

	prime_check(fd, cd.handle, cd.size);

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
		printf("ok: DRM device, KMS, dumb buffer with mmap, PRIME, "
		    "mode set\n");
	return failures != 0;
}
