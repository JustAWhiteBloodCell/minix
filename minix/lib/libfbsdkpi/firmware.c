/*
 * firmware(9): the images of firmware for the drivers.
 *
 * firmware_get() gives an image that a driver registered
 * (firmware_register()), else it reads the file of the image from
 * FIRMWARE_DIR, as FreeBSD reads a raw image from /boot/firmware. The
 * directory is that of Linux: the names of the Linux drivers (LinuxKPI
 * request_firmware(), for example "i915/kbl_dmc_ver1_04.bin") are paths in
 * it. An image stays in memory while it has references; the last
 * firmware_put() with FIRMWARE_UNLOAD frees an image that was read from a
 * file.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/firmware.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/queue.h>

#include "fbsdkpi_host.h"

#define FIRMWARE_DIR	"/lib/firmware/"

static MALLOC_DEFINE(M_FIRMWARE, "firmware", "firmware images");

struct fw_image {
	struct firmware		 fw;
	LIST_ENTRY(fw_image)	 link;
	int			 refs;
	int			 file;	/* the data is from a file */
	char			 name[];
};

static LIST_HEAD(, fw_image) fw_images = LIST_HEAD_INITIALIZER(fw_images);
static struct mtx fw_mtx;
MTX_SYSINIT(fw_mtx, &fw_mtx, "firmware", MTX_DEF);

static struct fw_image *
fw_find(const char *name)
{
	struct fw_image *im;

	LIST_FOREACH(im, &fw_images, link)
		if (strcmp(im->name, name) == 0)
			return (im);
	return (NULL);
}

static struct fw_image *
fw_new(const char *name, const void *data, size_t size, unsigned int fwversion,
    int file)
{
	struct fw_image *im;
	size_t len = strlen(name) + 1;

	im = malloc(sizeof(*im) + len, M_FIRMWARE, M_WAITOK | M_ZERO);
	memcpy(im->name, name, len);
	im->fw.name = im->name;
	im->fw.data = data;
	im->fw.datasize = size;
	im->fw.version = fwversion;
	im->file = file;
	return (im);
}

const struct firmware *
firmware_register(const char *name, const void *data, size_t datasize,
    unsigned int fwversion, const struct firmware *parent __unused)
{
	struct fw_image *im;

	im = fw_new(name, data, datasize, fwversion, 0);
	mtx_lock(&fw_mtx);
	if (fw_find(name) != NULL) {
		mtx_unlock(&fw_mtx);
		free(im, M_FIRMWARE);
		return (NULL);
	}
	LIST_INSERT_HEAD(&fw_images, im, link);
	mtx_unlock(&fw_mtx);
	return (&im->fw);
}

int
firmware_unregister(const char *name)
{
	struct fw_image *im;
	int error = 0;

	mtx_lock(&fw_mtx);
	if ((im = fw_find(name)) == NULL)
		error = 0;
	else if (im->refs > 0)
		error = EBUSY;
	else
		LIST_REMOVE(im, link);
	mtx_unlock(&fw_mtx);
	if (im != NULL && error == 0)
		free(im, M_FIRMWARE);
	return (error);
}

/* A name of a file in FIRMWARE_DIR: no absolute path, no "..". */
static int
fw_name_ok(const char *name)
{
	const char *p;

	if (name[0] == '\0' || name[0] == '/')
		return (0);
	/* Examine each component of the name. */
	for (p = name;; p++) {
		if (strncmp(p, "..", 2) == 0 && (p[2] == '/' || p[2] == '\0'))
			return (0);
		if ((p = strchr(p, '/')) == NULL)
			return (1);
	}
}

const struct firmware *
firmware_get_flags(const char *name, uint32_t flags)
{
	struct fw_image *im, *old;
	char path[MAXPATHLEN];
	unsigned long size;
	void *data;
	int error;

	mtx_lock(&fw_mtx);
	if ((im = fw_find(name)) != NULL) {
		im->refs++;
		mtx_unlock(&fw_mtx);
		return (&im->fw);
	}
	mtx_unlock(&fw_mtx);

	if (!fw_name_ok(name) || snprintf(path, sizeof(path), "%s%s",
	    FIRMWARE_DIR, name) >= (int)sizeof(path))
		return (NULL);
	if ((error = fbsdkpi_host_read_file(path, &data, &size)) != 0) {
		if ((flags & FIRMWARE_GET_NOWARN) == 0)
			printf("firmware_get: cannot read %s: error %d\n", path,
			    error);
		return (NULL);
	}
	im = fw_new(name, data, size, 0, 1);
	im->refs = 1;
	mtx_lock(&fw_mtx);
	if ((old = fw_find(name)) != NULL) {
		/* Another thread read the image at the same time. */
		old->refs++;
		mtx_unlock(&fw_mtx);
		fbsdkpi_host_free(data);
		free(im, M_FIRMWARE);
		return (&old->fw);
	}
	LIST_INSERT_HEAD(&fw_images, im, link);
	mtx_unlock(&fw_mtx);
	return (&im->fw);
}

const struct firmware *
firmware_get(const char *name)
{

	return (firmware_get_flags(name, 0));
}

void
firmware_put(const struct firmware *p, int flags)
{
	struct fw_image *im = __containerof(p, struct fw_image, fw);
	int gone = 0;

	mtx_lock(&fw_mtx);
	if (--im->refs == 0 && im->file && (flags & FIRMWARE_UNLOAD) != 0) {
		LIST_REMOVE(im, link);
		gone = 1;
	}
	mtx_unlock(&fw_mtx);
	if (gone) {
		fbsdkpi_host_free(__DECONST(void *, im->fw.data));
		free(im, M_FIRMWARE);
	}
}
