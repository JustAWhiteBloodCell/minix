/*
 * The interface between the two parts of libfbsdvfs.
 *
 * As in libfbsdkpi, the FreeBSD part is compiled with the FreeBSD kernel
 * headers and the host part with the headers of MINIX-CS. This interface
 * uses only the basic C types.
 *
 * An error number is a positive number of FreeBSD. The numbers that a file
 * system gives are the same in the two systems, except EINTEGRITY: the host
 * part changes it.
 */
#ifndef _FBSDVFS_HOST_H_
#define _FBSDVFS_HOST_H_

/*
 * The host part.
 */

/*
 * Page aligned memory for buffers. The pages are present at once: a page
 * fault cannot fail later. NULL if there is no memory.
 */
void	*fbsdvfs_host_pages_alloc(unsigned long size);
void	 fbsdvfs_host_pages_free(void *ptr, unsigned long size);
/* The number of pages of memory of the system. */
unsigned long fbsdvfs_host_mem_pages(void);
/*
 * Nonzero if an allocation of 'size' bytes leaves too little free memory
 * for the system processes.
 */
int	 fbsdvfs_host_mem_low(unsigned long size);
/* Random bytes. */
void	 fbsdvfs_host_random(void *ptr, unsigned long len);

/*
 * The disk. Any thread can call these functions.
 * fbsdvfs_host_disk_rw() gives the number of bytes that it transferred, and
 * the error if it is not all of them.
 */
#define FBSDVFS_IOV_MAX	64

struct fbsdvfs_iov {
	void		*base;
	unsigned long	 len;
};

int	 fbsdvfs_host_disk_info(unsigned long long *size,
	    unsigned int *secsize);
int	 fbsdvfs_host_disk_writable(void);
long	 fbsdvfs_host_disk_rw(int write, long long off,
	    const struct fbsdvfs_iov *iov, int cnt, int *error);
int	 fbsdvfs_host_disk_flush(void);

/*
 * Copy the data of a read or a write request: 'cookie' is the request and
 * 'off' the offset in its data. Give 0 or EFAULT.
 */
int	 fbsdvfs_host_copy(void *cookie, unsigned long off, void *buf,
	    unsigned long len, int to_user);

/* The work of a thread of the receive pool. It does not return. */
void	 fbsdvfs_host_pool(void) __attribute__((__noreturn__));

/*
 * The FreeBSD part (server.c). A file has a number, as in the protocol of
 * VFS: the lower FBSDVFS_INO_BITS bits are the number that the file system
 * gives, and the upper bits are the number of the mount ('mnt', as FS_INO() of
 * <minix/vfsif.h>). A server that has only one mount uses mount 0. A function
 * gives 0 or an error number, unless the comment tells
 * otherwise. Any thread can call the functions, after fbsdkpi_init(); only
 * one thread calls fbsdvfs_mount() and fbsdvfs_unmount().
 */
#define FBSDVFS_INO_BITS	48
#define FBSDVFS_MOUNTS		4097	/* 0 to 4096 */

struct fbsdvfs_cred {
	unsigned int	uid;
	unsigned int	gid;
};

struct fbsdvfs_attr {
	unsigned long long ino;
	unsigned int	mode;		/* with the type of the file */
	unsigned int	nlink;
	unsigned int	uid;
	unsigned int	gid;
	unsigned long long rdev;	/* as fbsdvfs_mknod() got it */
	long long	size;
	unsigned long long blocks;	/* of 512 bytes */
	unsigned int	blksize;
	unsigned int	flags;		/* UF_* and SF_* */
	unsigned int	gen;
	long long	atime, mtime, ctime, birthtime;
	long		atimensec, mtimensec, ctimensec, birthtimensec;
};

struct fbsdvfs_statfs {
	unsigned long	bsize;		/* a fragment */
	unsigned long	iosize;		/* a block */
	unsigned long long blocks, bfree, files, ffree;
	long long	bavail;
	unsigned int	namemax;
	unsigned int	fsid[2];
};

/* Make 'n' threads that call fbsdvfs_host_pool(). */
void	 fbsdvfs_pool_start(int n);

/* Time stamps of fbsdvfs_utimes(). */
#define FBSDVFS_TIME_OMIT	(-1L)	/* nsec: do not change it */
#define FBSDVFS_TIME_NOW	(-2L)	/* nsec: the current time */

/*
 * Mount the file system of type 'fstype' on the disk. 'dev' names the
 * disk and 'on' the mount point in messages. The attributes are of the
 * root directory; VFS has one reference to it. If 'dev' is NULL, the file
 * system uses no disk of libfbsdvfs, and 'on' is also the source of the mount.
 */
int	 fbsdvfs_mount(unsigned int mnt, const char *fstype, const char *dev,
	    const char *on, int rdonly, struct fbsdvfs_attr *root);
/* Unmount; the requests for the mount ended. */
int	 fbsdvfs_unmount(unsigned int mnt);
int	 fbsdvfs_statfs(unsigned int mnt, struct fbsdvfs_statfs *st);
void	 fbsdvfs_sync(unsigned int mnt);

/*
 * Look up a name and give the file with a new reference of VFS. "." and
 * ".." are correct names. fbsdvfs_put() drops references and gives the number
 * of the references that VFS still has.
 */
int	 fbsdvfs_lookup(unsigned long long dir, const char *name,
	    struct fbsdvfs_attr *attr);
int	 fbsdvfs_put(unsigned long long ino, unsigned int count,
	    unsigned int *left);
int	 fbsdvfs_getattr(unsigned long long ino, struct fbsdvfs_attr *attr);

/*
 * Make a file. 'mode' has the type of the file. fbsdvfs_create() gives a
 * regular file with a new reference of VFS.
 */
int	 fbsdvfs_create(unsigned long long dir, const char *name,
	    unsigned int mode, const struct fbsdvfs_cred *cred,
	    struct fbsdvfs_attr *attr);
int	 fbsdvfs_mknod(unsigned long long dir, const char *name,
	    unsigned int mode, unsigned long long rdev,
	    const struct fbsdvfs_cred *cred);
int	 fbsdvfs_mkdir(unsigned long long dir, const char *name,
	    unsigned int mode, const struct fbsdvfs_cred *cred);
int	 fbsdvfs_symlink(unsigned long long dir, const char *name,
	    const char *target, const struct fbsdvfs_cred *cred);
int	 fbsdvfs_link(unsigned long long dir, const char *name,
	    unsigned long long ino);
int	 fbsdvfs_remove(unsigned long long dir, const char *name);
int	 fbsdvfs_rmdir(unsigned long long dir, const char *name);
int	 fbsdvfs_rename(unsigned long long fdir, const char *fname,
	    unsigned long long tdir, const char *tname);

/*
 * Read and write. 'cookie' is for fbsdvfs_host_copy(). Give the number of
 * bytes, or -E for the error E.
 */
long	 fbsdvfs_read(unsigned long long ino, void *cookie, unsigned long len,
	    long long off);
long	 fbsdvfs_write(unsigned long long ino, void *cookie,
	    unsigned long len, long long off);
long	 fbsdvfs_readlink(unsigned long long ino, char *buf,
	    unsigned long len);

/*
 * Read directory entries from the position '*off', and call 'add' for each
 * entry. The number of the file is without the mount. The function 'add' gives 0
 * if the entry has no space: the read stops before the entry. '*off' is
 * the position of the next read.
 */
int	 fbsdvfs_readdir(unsigned long long ino, long long *off,
	    int (*add)(void *arg, unsigned long long ino, const char *name,
	    unsigned int namelen, unsigned int type), void *arg);

int	 fbsdvfs_truncate(unsigned long long ino, long long size);
/* Clear a part of a file; the size does not change. */
int	 fbsdvfs_zero(unsigned long long ino, long long start, long long end);
int	 fbsdvfs_chmod(unsigned long long ino, unsigned int mode);
int	 fbsdvfs_chown(unsigned long long ino, unsigned int uid,
	    unsigned int gid);
int	 fbsdvfs_utimes(unsigned long long ino, long long asec, long ansec,
	    long long msec, long mnsec);

#endif /* !_FBSDVFS_HOST_H_ */
