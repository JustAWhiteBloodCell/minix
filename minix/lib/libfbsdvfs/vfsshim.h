/*
 * The functions and the types that the files of the FreeBSD part of
 * libfbsdvfs use from each other. They are not FreeBSD functions.
 */
#ifndef _FBSDVFS_SHIM_H_
#define _FBSDVFS_SHIM_H_

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/buf.h>
#include <sys/queue.h>
#include <sys/tree.h>

/*
 * A batch of I/O requests (geom.c). A buffer with 'plug' set goes to the
 * batch when its strategy function gives it to the disk.
 * fbsdvfs_plug_run() does the I/O of the first requests that are together
 * on the disk in the calling thread, and queues the others.
 * fbsdvfs_plug_queue() queues all of them.
 */
struct fbsdvfs_buf;
struct fbsdvfs_plug {
	STAILQ_HEAD(, fbsdvfs_buf) reqs;
};

void	fbsdvfs_plug_init(struct fbsdvfs_plug *plug);
void	fbsdvfs_plug_run(struct fbsdvfs_plug *plug);
void	fbsdvfs_plug_queue(struct fbsdvfs_plug *plug);

/* A buffer of the cache (bio.c): all buffers are part of this structure. */
struct fbsdvfs_buf {
	struct fbsdvfs_plug	*plug;
	STAILQ_ENTRY(fbsdvfs_buf) plug_link;
	RB_ENTRY(fbsdvfs_buf)	 io_link;	/* on the I/O queue */
	struct bufobj		*io_bo;		/* the disk */
	struct buf		 buf;		/* last: it has no fixed size */
};

#define	XBUF(bp)	__containerof(bp, struct fbsdvfs_buf, buf)

/* cred.c: the credential of the superuser, for this thread, and a new one. */
extern struct ucred fbsdvfs_root_cred;
void	fbsdvfs_thread_init(void);
struct ucred *fbsdvfs_crget(uid_t uid, gid_t gid);
/* A flag of cr_flags: the credential has only the privileges of its user. */
#define	FBSDVFS_CRED_USER	0x80000000

/* namecache.c: the vnode of the disk of the mount, for namei(9). */
extern struct vnode *fbsdvfs_disk_vnode;

/* server.c: dounmount() of ffs_fsfail_cleanup_locked() (see the ufs Makefile). */
int	fbsdvfs_fsfail_unmount(struct mount *mp, uint64_t flags,
	    struct thread *td);

#endif /* !_FBSDVFS_SHIM_H_ */
