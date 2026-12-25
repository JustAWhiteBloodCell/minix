/*
 * dmabufsize: lseek(2) with SEEK_END on a dma-buf descriptor gives the size
 * of the buffer, and SEEK_SET then gives 0.
 *
 * Root cause: the descriptor of a dma-buf (PRIME export) is a file of a
 * minor of the DRM driver, made by copyfd(2) (COPYFD_NEWCDEV). VFS does
 * lseek itself, with the size of the vnode, and that size was 0. Mesa
 * (iris) gets the size of an imported dma-buf with lseek and reserves that
 * much of the GPU address space for it. With size 0 the next buffer got
 * the same address, the execbuffer ioctl gave ENOSPC for the overlap, and
 * iris called abort(): the X server stopped when a GL client started.
 */
#include <sys/ioctl.h>

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>

int
main(void)
{
	struct drm_mode_create_dumb create;
	int fd, prime, failures = 0;
	off_t end, set;

	if ((fd = open("/dev/dri/card0", O_RDWR)) < 0) {
		perror("FAIL: open /dev/dri/card0");
		return 1;
	}
	memset(&create, 0, sizeof(create));
	create.width = 300;
	create.height = 300;
	create.bpp = 32;
	if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) != 0) {
		perror("FAIL: DRM_IOCTL_MODE_CREATE_DUMB");
		return 1;
	}
	if (drmPrimeHandleToFD(fd, create.handle, DRM_CLOEXEC, &prime) != 0) {
		perror("FAIL: drmPrimeHandleToFD");
		return 1;
	}
	end = lseek(prime, 0, SEEK_END);
	if (end != (off_t)create.size) {
		printf("FAIL: lseek(SEEK_END) of the dma-buf gives %lld, not the "
		    "size %llu of the buffer\n", (long long)end,
		    (unsigned long long)create.size);
		failures++;
	}
	set = lseek(prime, 0, SEEK_SET);
	if (set != 0) {
		printf("FAIL: lseek(SEEK_SET) of the dma-buf gives %lld, not 0\n",
		    (long long)set);
		failures++;
	}
	close(prime);
	close(fd);
	if (failures == 0)
		printf("dmabufsize: all checks pass\n");
	return failures != 0;
}
