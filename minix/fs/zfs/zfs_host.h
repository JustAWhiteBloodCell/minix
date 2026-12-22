/*
 * The interface between the two parts of the ZFS service (docs/zfs.md): the
 * FreeBSD part (with the kernel headers of FreeBSD) and the host part (with
 * the headers of MINIX-CS). It uses only types that are the same in both.
 *
 * The functions give 0 or a positive error number.
 */
#ifndef ZFS_HOST_H
#define ZFS_HOST_H

/* A disk of a pool. */
struct zfs_disk;

int	zfs_host_disk_open(const char *path, int writable,
	    struct zfs_disk **diskp);
void	zfs_host_disk_close(struct zfs_disk *disk);
int	zfs_host_disk_info(struct zfs_disk *disk, unsigned long long *size,
	    unsigned int *secsize);
int	zfs_host_disk_rw(struct zfs_disk *disk, int write, void *buf,
	    unsigned long len, long long off);
int	zfs_host_disk_flush(struct zfs_disk *disk);

/*
 * A file of another file system, for example the cache file with the
 * configuration of the pools. '*done' is the number of bytes.
 */
int	zfs_host_file_open(const char *path, int writable, int create,
	    int truncate, unsigned int mode, int *fdp);
void	zfs_host_file_close(int fd);
int	zfs_host_file_rw(int fd, int write, void *buf, unsigned long len,
	    long long off, unsigned long *done);
int	zfs_host_file_stat(int fd, unsigned long long *size,
	    unsigned int *mode);
int	zfs_host_file_sync(int fd);
int	zfs_host_file_unlink(const char *path);

/* Set the ID of the computer, before the start of ZFS (compat.c). */
void	zfs_set_hostid(unsigned long hostid);

/* Close all pools, before the service ends (compat.c). */
void	zfs_service_stop(void);

/* The user of the process 'endpt'. 'ngroups' is the size of 'groups'. */
int	zfs_host_user(int endpt, unsigned int *uid, unsigned int *gid,
	    unsigned int *groups, int *ngroups);


#endif /* !ZFS_HOST_H */
