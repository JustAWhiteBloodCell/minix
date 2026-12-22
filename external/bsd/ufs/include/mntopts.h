/* mntopts.h of FreeBSD: the functions that the UFS utilities use. */
#ifndef _UFS_MNTOPTS_H_
#define _UFS_MNTOPTS_H_

struct statfs;
struct iovec;

/*
 * The mount of a block device or of a mount point, or NULL if 'name' is not
 * mounted.
 */
struct statfs *getmntpoint(const char *name);
/*
 * A utility changed the file system of the mount: if it is mounted
 * read-only, the server must read it again. Give 0 if this is not
 * necessary, else 1 and a message through 'prtmsg'.
 */
int	chkdoreload(struct statfs *, void (*prtmsg)(const char *, ...)
	    __printflike(1, 2));
void	build_iovec(struct iovec **iov, int *iovlen, const char *name,
	    void *val, size_t len);

#endif /* !_UFS_MNTOPTS_H_ */
