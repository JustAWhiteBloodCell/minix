/*
 * The ZFS service, the host part: disks and files (zfs_host.h).
 */
#include <minix/drivers.h>
#include <minix/bdev.h>
#include <minix/dmap.h>
#include <minix/sysinfo.h>
#include <sys/dkio.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "servers/vfs/const.h"
#include "servers/vfs/dmap.h"

#include "zfs_host.h"

/* The most bytes of one request for a driver. */
#define DISK_CHUNK		(1024 * 1024)
/* The sector size of a disk whose driver does not tell it. */
#define SECTOR_SIZE_DEFAULT	512

struct zfs_disk {
	dev_t	dev;
};

/* The errors of MINIX-CS services are negative. */
static int
host_errno(int r)
{

	return r < 0 && r >= ELAST ? -r : -(EIO);
}

/*
 * Tell libbdev the driver of a disk. VFS has the table of the drivers. The
 * table is large: it is not on the stack, and disk_open_lock protects it.
 */
static pthread_mutex_t disk_open_lock = PTHREAD_MUTEX_INITIALIZER;
static struct dmap dmap_tab[NR_DEVICES];

static int
disk_driver(dev_t dev)
{
	int r;

	if (major(dev) >= NR_DEVICES)
		return ENXIO;
	r = getsysinfo(VFS_PROC_NR, SI_DMAP_TAB, dmap_tab, sizeof(dmap_tab));
	if (r != OK)
		return r;
	if (dmap_tab[major(dev)].dmap_driver == NONE)
		return ENXIO;
	bdev_driver(dev, dmap_tab[major(dev)].dmap_label);
	return OK;
}

int
zfs_host_disk_open(const char *path, int writable, struct zfs_disk **diskp)
{
	struct zfs_disk *disk;
	struct stat st;
	int r;

	if (stat(path, &st) != 0)
		return errno;
	if (!S_ISBLK(st.st_mode))
		return -(ENOTBLK);
	if ((disk = malloc(sizeof(*disk))) == NULL)
		return -(ENOMEM);
	disk->dev = st.st_rdev;

	pthread_mutex_lock(&disk_open_lock);
	r = disk_driver(disk->dev);
	if (r == OK)
		r = bdev_open(disk->dev, writable ?
		    BDEV_R_BIT | BDEV_W_BIT : BDEV_R_BIT);
	pthread_mutex_unlock(&disk_open_lock);
	if (r != OK) {
		free(disk);
		return host_errno(r);
	}
	*diskp = disk;
	return 0;
}

void
zfs_host_disk_close(struct zfs_disk *disk)
{

	(void)bdev_close(disk->dev);
	free(disk);
}

int
zfs_host_disk_info(struct zfs_disk *disk, unsigned long long *size,
    unsigned int *secsize)
{
	off_t media;
	u_int sector;
	int r;

	if ((r = bdev_ioctl(disk->dev, DIOCGMEDIASIZE, &media, NONE)) != OK)
		return host_errno(r);
	if (bdev_ioctl(disk->dev, DIOCGSECTORSIZE, &sector, NONE) != OK)
		sector = SECTOR_SIZE_DEFAULT;
	*size = media;
	*secsize = sector;
	return 0;
}

int
zfs_host_disk_rw(struct zfs_disk *disk, int write, void *buf,
    unsigned long len, long long off)
{
	char *p = buf;
	size_t n;
	ssize_t r;

	/* A driver can transfer less than the request. */
	for (; len > 0; p += r, off += r, len -= r) {
		n = MIN(len, DISK_CHUNK);
		if (write)
			r = bdev_write(disk->dev, off, p, n, BDEV_NOFLAGS);
		else
			r = bdev_read(disk->dev, off, p, n, BDEV_NOFLAGS);
		if (r < 0)
			return host_errno(r);
		if (r == 0)	/* the end of the disk */
			return -(EIO);
	}
	return 0;
}

int
zfs_host_disk_flush(struct zfs_disk *disk)
{
	int r;

	r = bdev_ioctl(disk->dev, DIOCFLUSH, NULL, NONE);
	return r == OK ? 0 : host_errno(r);
}

int
zfs_host_file_open(const char *path, int writable, int create, int truncate,
    unsigned int mode, int *fdp)
{
	int flags;

	flags = O_CLOEXEC | (writable ? O_RDWR : O_RDONLY);
	if (create)
		flags |= O_CREAT;
	if (truncate)
		flags |= O_TRUNC;
	*fdp = open(path, flags, mode);
	return *fdp < 0 ? errno : 0;
}

void
zfs_host_file_close(int fd)
{

	(void)close(fd);
}

int
zfs_host_file_rw(int fd, int write, void *buf, unsigned long len,
    long long off, unsigned long *done)
{
	char *p = buf;
	ssize_t r;

	for (*done = 0; *done < len; *done += r) {
		if (write)
			r = pwrite(fd, p + *done, len - *done, off + *done);
		else
			r = pread(fd, p + *done, len - *done, off + *done);
		if (r < 0)
			return errno;
		if (r == 0)
			break;
	}
	return 0;
}

int
zfs_host_file_stat(int fd, unsigned long long *size, unsigned int *mode)
{
	struct stat st;

	if (fstat(fd, &st) != 0)
		return errno;
	*size = st.st_size;
	*mode = st.st_mode;
	return 0;
}

int
zfs_host_file_sync(int fd)
{

	return fsync(fd) != 0 ? errno : 0;
}

int
zfs_host_file_unlink(const char *path)
{

	return unlink(path) != 0 ? errno : 0;
}

int
zfs_host_user(int endpt, unsigned int *uid, unsigned int *gid,
    unsigned int *groups, int *ngroups)
{
	struct sockcred sc;
	int r;

	if ((r = getsockcred(endpt, &sc, groups, *ngroups)) != OK)
		return host_errno(r);
	*uid = sc.sc_euid;
	*gid = sc.sc_egid;
	*ngroups = sc.sc_ngroups;
	return 0;
}
