/*
 * libfbsdvfs, the host part: the functions that its files share.
 */
#ifndef _FBSDVFS_SERVICE_H_
#define _FBSDVFS_SERVICE_H_

/*
 * The error numbers of the system services are negative; those of the
 * FreeBSD part are positive. The numbers agree up to EOVERFLOW (84).
 */
static inline int
service_error(int error)
{

	if (error == 0)
		return OK;
	return (error > 0 && error <= 84) ? -error : EIO;
}

static inline int
service_errno(int r)
{

	return (r < 0 && r >= -84) ? -r : -(EIO);
}

void	service_disk_init(void);
void	service_random_init(void);
int	service_disk_open(dev_t dev, int writable);
void	service_disk_close(void);
ssize_t	service_disk_raw(struct fsdriver_data *data, size_t bytes, off_t pos,
	    int write);
ssize_t	service_dev_raw(dev_t dev, struct fsdriver_data *data, size_t bytes,
	    off_t pos, int write);

/* The pages of files in the cache of VM (mapcache.c). */
void	mapcache_init(void);
void	mapcache_mount(unsigned int mnt, dev_t dev);
void	mapcache_unmount(unsigned int mnt);
ssize_t	mapcache_peek(ino_t ino, size_t bytes, off_t pos);
ssize_t	mapcache_poke(ino_t ino, size_t bytes, off_t pos);
void	mapcache_read(ino_t ino, off_t pos, size_t bytes);
long	mapcache_write(ino_t ino, struct fsdriver_data *data, size_t bytes,
	    off_t pos);
int	mapcache_trunc(ino_t ino, off_t start, off_t end);
void	mapcache_forget(ino_t ino);
void	mapcache_sync(unsigned int mnt);

#endif /* !_FBSDVFS_SERVICE_H_ */
