/*
 * The GTT mmap of i915: a process maps a GEM object through the GTT
 * aperture (DRM_IOCTL_I915_GEM_MMAP_GTT and mmap(2) of the fake offset),
 * writes it, and reads the same data with DRM_IOCTL_I915_GEM_PREAD. The
 * intel driver of Xorg (SNA) uses GTT maps for tiled buffers, for example
 * the scanout buffer.
 *
 * Root cause: the GTT fault of i915 (vm_fault_gtt()) puts the aperture
 * pages into the mapping with lkpi_vmf_insert_pfn_prot_locked(), which
 * needs a fictitious page for each of them (PHYS_TO_VM_PAGE()). FreeBSD
 * registers the aperture in the fbdev emulation, which MINIX-CS does not
 * have: PHYS_TO_VM_PAGE() gave NULL, the fault gave SIGBUS, and mmap(2)
 * failed with EFAULT.
 *
 * On a node with no i915 device the check does nothing. The program
 * writes a "FAIL:" line for each failure and exits with 1 if a check fails.
 */
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "drmtest_uapi.h"

struct i915_gem_create {
	uint64_t	size;
	uint32_t	handle;
	uint32_t	pad;
};

struct i915_gem_mmap_gtt {
	uint32_t	handle;
	uint32_t	pad;
	uint64_t	offset;
};

struct i915_gem_pread {
	uint32_t	handle;
	uint32_t	pad;
	uint64_t	offset;
	uint64_t	size;
	uint64_t	data_ptr;
};

#define DRM_COMMAND_BASE	0x40
#define I915_GEM_CREATE		DRM_IOWR(DRM_COMMAND_BASE + 0x1b, \
				    struct i915_gem_create)
#define I915_GEM_PREAD		_IOW(DRM_IOCTL_BASE, DRM_COMMAND_BASE + 0x1c, \
				    struct i915_gem_pread)
#define I915_GEM_MMAP_GTT	DRM_IOWR(DRM_COMMAND_BASE + 0x24, \
				    struct i915_gem_mmap_gtt)

#define SIZE	(256 * 1024)

static int failures;
static uint32_t buf[SIZE / 4];

#define FAIL(...) do { printf("FAIL: " __VA_ARGS__); failures++; } while (0)

int
main(void)
{
	struct drm_version v;
	struct i915_gem_create c;
	struct i915_gem_mmap_gtt g;
	struct i915_gem_pread pr;
	volatile uint32_t *p;
	char name[32];
	int fd, i;

	alarm(60);
	if ((fd = open("/dev/dri/card0", O_RDWR)) < 0) {
		printf("skip: no /dev/dri/card0\n");
		return 0;
	}
	memset(&v, 0, sizeof(v));
	memset(name, 0, sizeof(name));
	v.name = name;
	v.name_len = sizeof(name) - 1;
	if (ioctl(fd, DRM_IOCTL_VERSION, &v) != 0 || strcmp(name, "i915") != 0) {
		printf("skip: /dev/dri/card0 is not i915\n");
		return 0;
	}

	memset(&c, 0, sizeof(c));
	c.size = SIZE;
	if (ioctl(fd, I915_GEM_CREATE, &c) != 0) {
		printf("FAIL: GEM_CREATE: %s\n", strerror(errno));
		return 1;
	}
	memset(&g, 0, sizeof(g));
	g.handle = c.handle;
	if (ioctl(fd, I915_GEM_MMAP_GTT, &g) != 0) {
		printf("FAIL: GEM_MMAP_GTT: %s\n", strerror(errno));
		return 1;
	}
	p = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, g.offset);
	if (p == MAP_FAILED) {
		printf("FAIL: mmap of the GTT offset 0x%llx: %s\n",
		    (unsigned long long)g.offset, strerror(errno));
		return 1;
	}
	for (i = 0; i < SIZE / 4; i++)
		p[i] = 0x9150000 + i;
	for (i = 0; i < SIZE / 4; i++)
		if (p[i] != 0x9150000 + (uint32_t)i) {
			FAIL("word %d of the GTT map is 0x%x\n", i, p[i]);
			break;
		}

	memset(&pr, 0, sizeof(pr));
	pr.handle = c.handle;
	pr.size = SIZE;
	pr.data_ptr = (uintptr_t)buf;
	if (ioctl(fd, I915_GEM_PREAD, &pr) != 0)
		FAIL("GEM_PREAD: %s\n", strerror(errno));
	else
		for (i = 0; i < SIZE / 4; i++)
			if (buf[i] != 0x9150000 + (uint32_t)i) {
				FAIL("PREAD: word %d is 0x%x\n", i, buf[i]);
				break;
			}
	munmap((void *)p, SIZE);
	close(fd);
	if (failures == 0)
		printf("ok: a GTT map of a GEM object\n");
	return failures != 0;
}
