/*
 * gemexec: check that an Intel GPU (i915) runs commands. Use it on a real
 * computer with an Intel GPU of generation 8 or later.
 *
 *   gemexec [-n COUNT] [-N] [-s] [-t MS] [DEVICE]
 *
 * For each engine (render and blitter), the program makes a batch buffer
 * with MI_STORE_DWORD_IMM, which writes a value to a target buffer, and
 * submits it with DRM_IOCTL_I915_GEM_EXECBUFFER2. A relocation gives the
 * address of the target in the batch. The program waits for the batch
 * (DRM_IOCTL_I915_GEM_WAIT), then reads the target (GEM_PREAD). Each of
 * the COUNT (default 100) batches writes a different value. The program
 * shows the time of one batch.
 *
 * With -s (stream), the program submits all batches without a wait, and
 * waits only for the last one, as the intel driver of Xorg does. With -t,
 * a timer sends SIGALRM each MS milliseconds (with SA_RESTART), as the
 * scheduler of Xorg does: the ioctls must not fail because of the signal.
 * With -N, the program opens the device with O_NONBLOCK, as the intel
 * driver of Xorg does: then EXECBUFFER2 gives EAGAIN while the ring is
 * full, and the program tries again.
 *
 * The program writes a "FAIL:" line for each failure, and exits with 1 if
 * a check fails. DEVICE is /dev/dri/card0 if not given. Compile it with
 * -I/usr/X11R7/include/libdrm (the uapi headers of libdrm).
 */
#include <sys/ioctl.h>
#include <sys/time.h>

#include <signal.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <drm.h>
#include <i915_drm.h>

#define MI_STORE_DWORD_IMM	((0x20u << 23) | 2)	/* 64-bit address */
#define MI_BATCH_BUFFER_END	(0x0au << 23)
#define BUF_SIZE		4096
#define WAIT_NS			1000000000LL	/* one second */

static int failures;
static int stream;
static volatile unsigned long alarms;

static void
on_alarm(int sig __unused)
{

	alarms++;
}

#define FAIL(...) do {							\
	printf("FAIL: " __VA_ARGS__);					\
	failures++;							\
} while (0)

static int
xioctl(int fd, unsigned long req, void *arg, const char *name)
{

	unsigned long tries;

	/* Try again after EINTR and EAGAIN, as libdrm does, a limited time. */
	for (tries = 0; tries < 100000; tries++) {
		if (ioctl(fd, req, arg) == 0)
			return 0;
		if (errno != EINTR && errno != EAGAIN)
			break;
	}
	FAIL("%s: %s\n", name, strerror(errno));
	return -1;
}

static int
get_param(int fd, int param, int *value)
{
	struct drm_i915_getparam gp;

	memset(&gp, 0, sizeof(gp));
	gp.param = param;
	gp.value = value;
	return ioctl(fd, DRM_IOCTL_I915_GETPARAM, &gp);
}

static uint32_t
gem_create(int fd)
{
	struct drm_i915_gem_create c;

	memset(&c, 0, sizeof(c));
	c.size = BUF_SIZE;
	if (xioctl(fd, DRM_IOCTL_I915_GEM_CREATE, &c, "GEM_CREATE"))
		return 0;
	return c.handle;
}

static int
gem_rw(int fd, uint32_t handle, void *data, size_t size, int write)
{
	struct drm_i915_gem_pwrite pw;
	struct drm_i915_gem_pread pr;

	if (write) {
		memset(&pw, 0, sizeof(pw));
		pw.handle = handle;
		pw.size = size;
		pw.data_ptr = (uintptr_t)data;
		return xioctl(fd, DRM_IOCTL_I915_GEM_PWRITE, &pw, "GEM_PWRITE");
	}
	memset(&pr, 0, sizeof(pr));
	pr.handle = handle;
	pr.size = size;
	pr.data_ptr = (uintptr_t)data;
	return xioctl(fd, DRM_IOCTL_I915_GEM_PREAD, &pr, "GEM_PREAD");
}

static void
gem_close(int fd, uint32_t handle)
{
	struct drm_gem_close gc;

	memset(&gc, 0, sizeof(gc));
	gc.handle = handle;
	xioctl(fd, DRM_IOCTL_GEM_CLOSE, &gc, "GEM_CLOSE");
}

/* Run 'count' batches on an engine. Return 0 if all values arrived. */
static int
run_engine(int fd, unsigned int engine, const char *name, int count)
{
	struct drm_i915_gem_relocation_entry reloc;
	struct drm_i915_gem_exec_object2 obj[2];
	struct drm_i915_gem_execbuffer2 eb;
	struct drm_i915_gem_wait wait;
	struct timeval t0, t1;
	uint32_t target, batch, cmd[8], value, got;
	int i, bad = 0;
	double us;

	if ((target = gem_create(fd)) == 0 || (batch = gem_create(fd)) == 0)
		return -1;
	gettimeofday(&t0, NULL);
	for (i = 0; i < count && !bad; i++) {
		value = 0xc0de0000u + (engine << 12) + i;
		got = 0;
		if (!stream && gem_rw(fd, target, &got, sizeof(got), 1))
			break;
		memset(cmd, 0, sizeof(cmd));
		cmd[0] = MI_STORE_DWORD_IMM;
		cmd[1] = 0;		/* the relocation writes the address */
		cmd[2] = 0;
		cmd[3] = value;
		cmd[4] = MI_BATCH_BUFFER_END;
		if (gem_rw(fd, batch, cmd, sizeof(cmd), 1))
			break;

		memset(&reloc, 0, sizeof(reloc));
		reloc.offset = 1 * sizeof(uint32_t);
		reloc.target_handle = target;
		reloc.presumed_offset = -1;	/* the kernel must write it */
		reloc.read_domains = I915_GEM_DOMAIN_INSTRUCTION;
		reloc.write_domain = I915_GEM_DOMAIN_INSTRUCTION;
		memset(obj, 0, sizeof(obj));
		obj[0].handle = target;
		obj[1].handle = batch;	/* the batch is the last object */
		obj[1].relocation_count = 1;
		obj[1].relocs_ptr = (uintptr_t)&reloc;
		memset(&eb, 0, sizeof(eb));
		eb.buffers_ptr = (uintptr_t)obj;
		eb.buffer_count = 2;
		eb.batch_len = 8 * sizeof(uint32_t);
		eb.flags = engine;
		if (xioctl(fd, DRM_IOCTL_I915_GEM_EXECBUFFER2, &eb,
		    "GEM_EXECBUFFER2")) {
			bad = 1;
			break;
		}

		if (stream && i < count - 1)
			continue;
		memset(&wait, 0, sizeof(wait));
		wait.bo_handle = target;
		wait.timeout_ns = WAIT_NS;
		if (ioctl(fd, DRM_IOCTL_I915_GEM_WAIT, &wait) != 0) {
			FAIL("%s: batch %d: GEM_WAIT: %s\n", name, i,
			    strerror(errno));
			bad = 1;
			break;
		}
		if (gem_rw(fd, target, &got, sizeof(got), 0) != 0 ||
		    got != value) {
			FAIL("%s: batch %d: the target has 0x%08x, not "
			    "0x%08x\n", name, i, got, value);
			bad = 1;
		}
	}
	gettimeofday(&t1, NULL);
	us = (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_usec - t0.tv_usec);
	if (!bad && i == count)
		printf("%s: %d batches, %.0f us each\n", name, count,
		    us / count);
	gem_close(fd, batch);
	gem_close(fd, target);
	return bad ? -1 : 0;
}

int
main(int argc, char **argv)
{
	const char *path = "/dev/dri/card0";
	struct itimerval it;
	struct sigaction sa;
	int c, fd, count = 100, devid = 0, value = 0, ms = 0, oflags = O_RDWR;

	setvbuf(stdout, NULL, _IOLBF, 0);
	while ((c = getopt(argc, argv, "n:Nst:")) != -1)
		switch (c) {
		case 'n':
			count = atoi(optarg);
			break;
		case 'N':
			oflags |= O_NONBLOCK;
			break;
		case 's':
			stream = 1;
			break;
		case 't':
			ms = atoi(optarg);
			break;
		default:
			fprintf(stderr, "usage: gemexec [-n COUNT] [-N] [-s] "
			    "[-t MS] [DEVICE]\n");
			return 2;
		}
	if (optind < argc)
		path = argv[optind];
	if (ms > 0) {
		/* SIGALRM is the timer: the time limit is a CPU time limit. */
		memset(&sa, 0, sizeof(sa));
		sa.sa_handler = on_alarm;
		sa.sa_flags = SA_RESTART;
		sigaction(SIGALRM, &sa, NULL);
		memset(&it, 0, sizeof(it));
		it.it_interval.tv_usec = it.it_value.tv_usec = ms * 1000;
		setitimer(ITIMER_REAL, &it, NULL);
		memset(&it, 0, sizeof(it));
		it.it_value.tv_sec = 60;
		setitimer(ITIMER_VIRTUAL, &it, NULL);
	} else
		alarm(60);
	if ((fd = open(path, oflags)) < 0) {
		printf("FAIL: %s: %s\n", path, strerror(errno));
		return 1;
	}
	if (get_param(fd, I915_PARAM_CHIPSET_ID, &devid) != 0) {
		printf("FAIL: I915_PARAM_CHIPSET_ID: %s (not i915?)\n",
		    strerror(errno));
		return 1;
	}
	if (get_param(fd, I915_PARAM_HAS_EXECBUF2, &value) != 0 || !value)
		FAIL("no EXECBUFFER2\n");
	printf("i915 device 0x%04x\n", devid);
	run_engine(fd, I915_EXEC_RENDER, "render", count);
	if (get_param(fd, I915_PARAM_HAS_BLT, &value) == 0 && value)
		run_engine(fd, I915_EXEC_BLT, "blitter", count);
	close(fd);
	if (ms > 0)
		printf("%lu timer signals\n", alarms);
	printf("%d failures\n", failures);
	return failures != 0;
}
