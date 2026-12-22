/*
 * The files that ZFS uses itself (sys/zfs_file.h): the cache file with the
 * configuration of the pools, and pools in files. They are in other file
 * systems, which VFS of MINIX-CS has. This file takes the place of
 * zfs_file_os.c of FreeBSD.
 *
 * A struct file of zfs_file_open() has the type DTYPE_VNODE and the file
 * descriptor of the service in f_data. A struct file of zfs_file_get() is a
 * device of the service that a program opened.
 */
#include <sys/zfs_context.h>
#include <sys/zfs_file.h>
#include <sys/conf.h>
#include <sys/file.h>
#include <sys/filedesc.h>
#include <sys/malloc.h>
#include <sys/proc.h>

#include "zfs_host.h"

static MALLOC_DEFINE(M_ZFSFILE, "zfsfile", "files of ZFS");

static int
file_fd(const zfs_file_t *fp)
{

	return ((int)(intptr_t)fp->f_data);
}

int
zfs_file_open(const char *path, int flags, int mode, cred_t *cr __unused,
    zfs_file_t **fpp)
{
	zfs_file_t *fp;
	int error, fd;

	error = zfs_host_file_open(path, (flags & O_ACCMODE) != O_RDONLY,
	    (flags & O_CREAT) != 0, (flags & O_TRUNC) != 0, mode, &fd);
	if (error != 0)
		return (SET_ERROR(error));
	fp = malloc(sizeof(*fp), M_ZFSFILE, M_WAITOK | M_ZERO);
	fp->f_type = DTYPE_VNODE;
	fp->f_data = (void *)(intptr_t)fd;
	*fpp = fp;
	return (0);
}

void
zfs_file_close(zfs_file_t *fp)
{

	if (fp->f_type != DTYPE_VNODE) {
		fdrop(fp, curthread);
		return;
	}
	zfs_host_file_close(file_fd(fp));
	free(fp, M_ZFSFILE);
}

/* Do a transfer at 'off'. Without 'resid', a short transfer is an error. */
static int
file_rw(zfs_file_t *fp, int write, void *buf, size_t len, loff_t off,
    ssize_t *resid)
{
	unsigned long done;
	int error;

	if (fp->f_type != DTYPE_VNODE)
		return (SET_ERROR(EINVAL));
	error = zfs_host_file_rw(file_fd(fp), write, buf, len, off, &done);
	if (error != 0)
		return (SET_ERROR(error));
	if (resid != NULL)
		*resid = len - done;
	else if (done != len)
		return (SET_ERROR(EIO));
	return (0);
}

int
zfs_file_pwrite(zfs_file_t *fp, const void *buf, size_t len, loff_t off,
    uint8_t ashift __unused, ssize_t *resid)
{

	return (file_rw(fp, 1, __DECONST(void *, buf), len, off, resid));
}

int
zfs_file_pread(zfs_file_t *fp, void *buf, size_t len, loff_t off,
    ssize_t *resid)
{

	return (file_rw(fp, 0, buf, len, off, resid));
}

/* A transfer at the offset of the file, which then changes. */
static int
file_rw_offset(zfs_file_t *fp, int write, void *buf, size_t len,
    ssize_t *resid)
{
	ssize_t left;
	int error;

	error = file_rw(fp, write, buf, len, fp->f_offset, &left);
	if (error != 0)
		return (error);
	fp->f_offset += len - left;
	if (resid != NULL)
		*resid = left;
	else if (left != 0)
		return (SET_ERROR(EIO));
	return (0);
}

int
zfs_file_write(zfs_file_t *fp, const void *buf, size_t len, ssize_t *resid)
{

	return (file_rw_offset(fp, 1, __DECONST(void *, buf), len, resid));
}

int
zfs_file_read(zfs_file_t *fp, void *buf, size_t len, ssize_t *resid)
{

	return (file_rw_offset(fp, 0, buf, len, resid));
}

int
zfs_file_seek(zfs_file_t *fp, loff_t *offp, int whence)
{
	zfs_file_attr_t attr;
	loff_t base;
	int error;

	switch (whence) {
	case L_SET:
		base = 0;
		break;
	case L_INCR:
		base = fp->f_offset;
		break;
	case L_XTND:
		if ((error = zfs_file_getattr(fp, &attr)) != 0)
			return (error);
		base = attr.zfa_size;
		break;
	default:
		return (SET_ERROR(EINVAL));
	}
	if (base + *offp < 0)
		return (SET_ERROR(EINVAL));
	fp->f_offset = *offp = base + *offp;
	return (0);
}

int
zfs_file_getattr(zfs_file_t *fp, zfs_file_attr_t *attr)
{
	unsigned long long size;
	unsigned int mode;
	int error;

	if (fp->f_type != DTYPE_VNODE)
		return (SET_ERROR(EINVAL));
	error = zfs_host_file_stat(file_fd(fp), &size, &mode);
	if (error != 0)
		return (SET_ERROR(error));
	attr->zfa_size = size;
	attr->zfa_mode = mode;
	return (0);
}

int
zfs_file_fsync(zfs_file_t *fp, int flags __unused)
{

	if (fp->f_type != DTYPE_VNODE)
		return (SET_ERROR(EINVAL));
	return (zfs_host_file_sync(file_fd(fp)));
}

int
zfs_file_deallocate(zfs_file_t *fp __unused, loff_t off __unused,
    loff_t len __unused)
{

	return (SET_ERROR(EOPNOTSUPP));
}

loff_t
zfs_file_off(zfs_file_t *fp)
{

	return (fp->f_offset);
}

int
zfs_file_unlink(const char *path)
{

	return (zfs_host_file_unlink(path));
}

/* The file of a descriptor of the program that called the service. */
zfs_file_t *
zfs_file_get(int fd)
{
	struct file *fp;

	return (fget(curthread, fd, &cap_no_rights, &fp) != 0 ? NULL : fp);
}

void
zfs_file_put(zfs_file_t *fp)
{

	zfs_file_close(fp);
}

/* The state of an open /dev/zfs. */
void *
zfs_file_private(zfs_file_t *fp)
{
	struct file *saved;
	void *data;
	int error;

	saved = curthread->td_fpop;
	curthread->td_fpop = fp;
	error = devfs_get_cdevpriv(&data);
	curthread->td_fpop = saved;
	return (error != 0 ? NULL : data);
}
