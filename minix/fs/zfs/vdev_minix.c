/*
 * The disks of a pool: a leaf vdev of ZFS on a block driver of MINIX-CS. It
 * takes the place of vdev_geom.c of FreeBSD.
 *
 * A request for a driver waits for its reply, thus the threads of a task
 * queue do the requests, as in vdev_file.c. ZFS keeps the order that it needs
 * with flushes.
 */
#include <sys/zfs_context.h>
#include <sys/spa.h>
#include <sys/spa_impl.h>
#include <sys/vdev_impl.h>
#include <sys/vdev_os.h>
#include <sys/fs/zfs.h>
#include <sys/zio.h>
#include <sys/abd.h>

#include "zfs_host.h"

/* The most requests at the same time, for all disks. */
#define DISK_THREADS	32

/* kmod_core.c uses this key for the GEOM code. */
uint_t zfs_geom_probe_vdev_key;

static taskq_t *disk_taskq;

static void
disk_taskq_init(void *arg __unused)
{

	disk_taskq = taskq_create("z_vdev_disk", DISK_THREADS, minclsyspri,
	    DISK_THREADS, INT_MAX, 0);
}
/* After system_taskq_init(), and before the module of ZFS. */
SYSINIT(zfs_disk_taskq, SI_SUB_VFS, SI_ORDER_ANY, disk_taskq_init, NULL);

static int
disk_open(vdev_t *vd, uint64_t *psize, uint64_t *max_psize,
    uint64_t *logical_ashift, uint64_t *physical_ashift, cred_t *cr __unused)
{
	struct zfs_disk *disk;
	unsigned long long size;
	unsigned int secsize;
	int error;

	if (vd->vdev_path == NULL || vd->vdev_path[0] != '/') {
		vd->vdev_stat.vs_aux = VDEV_AUX_BAD_LABEL;
		return (SET_ERROR(EINVAL));
	}
	/* A reopen only reads the size again. */
	if ((disk = vd->vdev_tsd) == NULL) {
		error = zfs_host_disk_open(vd->vdev_path,
		    (spa_mode(vd->vdev_spa) & SPA_MODE_WRITE) != 0, &disk);
		if (error != 0) {
			vd->vdev_stat.vs_aux = VDEV_AUX_OPEN_FAILED;
			return (SET_ERROR(error));
		}
		vd->vdev_tsd = disk;
	}

	error = zfs_host_disk_info(disk, &size, &secsize);
	if (error == 0 && (secsize > VDEV_PAD_SIZE || !ISP2(secsize)))
		error = EINVAL;
	if (error != 0) {
		vd->vdev_stat.vs_aux = VDEV_AUX_OPEN_FAILED;
		return (SET_ERROR(error));
	}
	*max_psize = *psize = size;
	*logical_ashift = highbit64(MAX(secsize, SPA_MINBLOCKSIZE)) - 1;
	*physical_ashift = 0;
	vd->vdev_nonrot = B_TRUE;
	vd->vdev_has_trim = B_FALSE;
	vd->vdev_has_securetrim = B_FALSE;
	vd->vdev_nowritecache = B_FALSE;
	return (0);
}

static void
disk_close(vdev_t *vd)
{

	if (vd->vdev_reopening || vd->vdev_tsd == NULL)
		return;
	zfs_host_disk_close(vd->vdev_tsd);
	vd->vdev_tsd = NULL;
}

/* A thread of the task queue does one request. */
static void
disk_io(void *arg)
{
	zio_t *zio = arg;
	struct zfs_disk *disk = zio->io_vd->vdev_tsd;
	void *buf;

	switch (zio->io_type) {
	case ZIO_TYPE_READ:
		buf = abd_borrow_buf(zio->io_abd, zio->io_size);
		zio->io_error = zfs_host_disk_rw(disk, 0, buf, zio->io_size,
		    zio->io_offset);
		abd_return_buf_copy(zio->io_abd, buf, zio->io_size);
		break;
	case ZIO_TYPE_WRITE:
		buf = abd_borrow_buf_copy(zio->io_abd, zio->io_size);
		zio->io_error = zfs_host_disk_rw(disk, 1, buf, zio->io_size,
		    zio->io_offset);
		abd_return_buf(zio->io_abd, buf, zio->io_size);
		break;
	case ZIO_TYPE_FLUSH:
		zio->io_error = zfs_host_disk_flush(disk);
		break;
	default:
		panic("zfs: disk request of type %d", zio->io_type);
	}
	if (zio->io_type == ZIO_TYPE_FLUSH)
		zio_interrupt(zio);
	else
		zio_delay_interrupt(zio);
}

static void
disk_io_start(zio_t *zio)
{
	vdev_t *vd = zio->io_vd;

	if (vd->vdev_tsd == NULL ||
	    (zio->io_type == ZIO_TYPE_FLUSH && !vdev_readable(vd))) {
		zio->io_error = SET_ERROR(ENXIO);
		zio_interrupt(zio);
		return;
	}
	switch (zio->io_type) {
	case ZIO_TYPE_READ:
	case ZIO_TYPE_WRITE:
		zio->io_target_timestamp = zio_handle_io_delay(zio);
		break;
	case ZIO_TYPE_FLUSH:
		if (zfs_nocacheflush) {
			zio_execute(zio);
			return;
		}
		break;
	default:
		zio->io_error = SET_ERROR(ENOTSUP);
		zio_interrupt(zio);
		return;
	}
	VERIFY3U(taskq_dispatch(disk_taskq, disk_io, zio, TQ_SLEEP), !=,
	    TASKQID_INVALID);
}

static void
disk_io_done(zio_t *zio __unused)
{
}

static void
disk_hold(vdev_t *vd __unused)
{
}

vdev_ops_t vdev_disk_ops = {
	.vdev_op_open = disk_open,
	.vdev_op_close = disk_close,
	.vdev_op_psize_to_asize = vdev_default_asize,
	.vdev_op_asize_to_psize = vdev_default_psize,
	.vdev_op_min_asize = vdev_default_min_asize,
	.vdev_op_io_start = disk_io_start,
	.vdev_op_io_done = disk_io_done,
	.vdev_op_hold = disk_hold,
	.vdev_op_rele = disk_hold,
	.vdev_op_xlate = vdev_default_xlate,
	.vdev_op_type = VDEV_TYPE_DISK,
	.vdev_op_leaf = B_TRUE
};

/* The search for the root pool at the start of the system. */
int
vdev_geom_read_pool_label(const char *name __unused,
    nvlist_t ***configs __unused, uint64_t *count __unused)
{

	return (SET_ERROR(ENOENT));
}
