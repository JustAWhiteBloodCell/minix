/*
 * libzutil: the functions for the disks of MINIX-CS. The other systems have
 * them in lib/libzutil/os of OpenZFS.
 */
#include <sys/ioctl.h>
#include <sys/stat.h>

#include <machine/partition.h>
#include <minix/partition.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <paths.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/vdev_impl.h>
#include <libzutil.h>

#include "zutil_import.h"

/* The size of a file or a disk. Return 0, or -1 with errno. */
static int
media_size(int fd, uint64_t *size)
{
	struct part_geom geom;
	struct stat st;

	if (fstat(fd, &st) != 0)
		return (-1);
	if (S_ISBLK(st.st_mode)) {
		if (ioctl(fd, DIOCGETP, &geom) != 0)
			return (-1);
		*size = geom.size;
	} else {
		*size = st.st_size;
	}
	return (0);
}

/* A pool keeps the path of a disk, and no other name. */
void
update_vdev_config_dev_strs(nvlist_t *nv)
{
	(void) nvlist_remove_all(nv, ZPOOL_CONFIG_DEVID);
	(void) nvlist_remove_all(nv, ZPOOL_CONFIG_PHYS_PATH);
}

void
update_vdev_config_dev_sysfs_path(nvlist_t *nv, const char *path,
    const char *key)
{
	(void) nv, (void) path, (void) key;
}

void
update_vdevs_config_dev_sysfs_path(nvlist_t *config)
{
	(void) config;
}

/* Read the labels of a disk or a file. */
void
zpool_open_func(void *arg)
{
	rdsk_node_t *rn = arg;
	struct stat st;
	nvlist_t *config;
	uint64_t size;
	int fd, num_labels;

	/* An open of a character device can wait or have an effect. */
	if (stat(rn->rn_name, &st) != 0 ||
	    !(S_ISREG(st.st_mode) || S_ISBLK(st.st_mode)))
		return;
	if ((fd = open(rn->rn_name, O_RDONLY | O_NONBLOCK | O_CLOEXEC)) < 0)
		return;
	if (media_size(fd, &size) == 0 && size >= SPA_MINDEVSIZE &&
	    zpool_read_label(fd, &config, &num_labels) == 0) {
		if (num_labels == 0) {
			nvlist_free(config);
		} else {
			rn->rn_config = config;
			rn->rn_num_labels = num_labels;
		}
	}
	(void) close(fd);
}

static const char *const default_import_path[] = { "/dev" };

const char *const *
zpool_default_search_paths(size_t *count)
{
	*count = nitems(default_import_path);
	return (default_import_path);
}

/* The disks and the partitions: the block devices in /dev. */
int
zpool_find_import_blkid(libpc_handle_t *hdl, pthread_mutex_t *lock,
    avl_tree_t **slice_cache)
{
	struct dirent *de;
	rdsk_node_t *slice;
	avl_index_t where;
	DIR *dir;

	if ((dir = opendir(_PATH_DEV)) == NULL)
		return (errno);
	*slice_cache = zutil_alloc(hdl, sizeof (avl_tree_t));
	avl_create(*slice_cache, slice_cache_compare, sizeof (rdsk_node_t),
	    offsetof(rdsk_node_t, rn_node));

	while ((de = readdir(dir)) != NULL) {
		if (de->d_type != DT_BLK)
			continue;
		slice = zutil_alloc(hdl, sizeof (rdsk_node_t));
		if (asprintf(&slice->rn_name, _PATH_DEV "%s",
		    de->d_name) == -1) {
			free(slice);
			continue;
		}
		slice->rn_vdev_guid = 0;
		slice->rn_lock = lock;
		slice->rn_avl = *slice_cache;
		slice->rn_hdl = hdl;
		slice->rn_labelpaths = B_FALSE;
		slice->rn_order = IMPORT_ORDER_DEFAULT;

		pthread_mutex_lock(lock);
		if (avl_find(*slice_cache, slice, &where) != NULL) {
			free(slice->rn_name);
			free(slice);
		} else {
			avl_insert(*slice_cache, slice, where);
		}
		pthread_mutex_unlock(lock);
	}
	(void) closedir(dir);
	return (0);
}

int
zfs_dev_flush(int fd)
{
	(void) fd;
	return (0);
}

/* ZFS uses the disk or the partition that the user gives. */
char *
zfs_strip_partition(const char *dev)
{
	return (strdup(dev));
}

int
zfs_append_partition(char *path, size_t max_len)
{
	return (strnlen(path, max_len));
}

const char *
zfs_strip_path(const char *path)
{
	size_t len = strlen(_PATH_DEV);

	return (strncmp(path, _PATH_DEV, len) == 0 ? path + len : path);
}

char *
zfs_get_underlying_path(const char *dev_name)
{
	return (dev_name == NULL ? NULL : realpath(dev_name, NULL));
}

boolean_t
zfs_dev_is_whole_disk(const char *dev_name)
{
	(void) dev_name;
	return (B_FALSE);
}

boolean_t
is_mpath_whole_disk(const char *path)
{
	(void) path;
	return (B_FALSE);
}

/* The device files are in /dev before a program can use a disk. */
int
zpool_label_disk_wait(const char *path, int timeout_ms)
{
	(void) timeout_ms;
	return (access(path, F_OK) == 0 ? 0 : errno);
}

/* The node of a disk is there when its driver runs: do not wait for it. */
int
zpool_disk_wait(const char *path)
{
	(void) path;
	return (ENOTSUP);
}
