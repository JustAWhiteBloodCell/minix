/*
 * libfbsdvfs: names.
 *
 * namei(9) finds only the disk of the mount. VFS of MINIX-CS follows the
 * paths and sends one name at a time (server.c).
 *
 * There is no cache of names: each look-up reads the directory. The
 * directory hash of UFS (UFS_DIRHASH) makes the look-up in a large directory
 * fast.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mount.h>
#include <sys/namei.h>
#include <sys/proc.h>
#include <sys/vnode.h>

#include <vm/uma.h>

#include "vfsshim.h"

uma_zone_t namei_zone;
u_int	ncsizefactor = 2;
struct nchstats nchstats;
/*
 * The root directory of the system is not in this process. rootvnode stands
 * for it: a vnode of no mount of this process. ffs_fsfail_cleanup_locked()
 * compares the mount of a failed disk with rootvnode->v_mount.
 */
static struct vnode root_elsewhere;
struct vnode *rootvnode = &root_elsewhere;
__uint32_t inotify_rename_cookie;

/* The vnode of the disk, with a reference of its own. */
struct vnode *fbsdvfs_disk_vnode;

static void
namei_init(void *arg __unused)
{

	namei_zone = uma_zcreate("NAMEI", MAXPATHLEN, NULL, NULL, NULL, NULL,
	    UMA_ALIGN_PTR, 0);
}
SYSINIT(fbsdvfs_namei, SI_SUB_VFS, SI_ORDER_SECOND, namei_init, NULL);

int
namei(struct nameidata *ndp)
{
	struct componentname *cnp = &ndp->ni_cnd;
	struct vnode *vp = fbsdvfs_disk_vnode;

	ndp->ni_vp = ndp->ni_dvp = NULL;
	if (vp == NULL || cnp->cn_nameiop != LOOKUP)
		return (ENOENT);
	cnp->cn_cred = curthread->td_ucred;
	cnp->cn_pnbuf = uma_zalloc(namei_zone, M_WAITOK);
	strlcpy(cnp->cn_pnbuf, ndp->ni_dirp, MAXPATHLEN);
	vref(vp);
	if (cnp->cn_flags & LOCKLEAF)
		vn_lock(vp, LK_EXCLUSIVE | LK_RETRY);
	ndp->ni_vp = vp;
	return (0);
}

int
vfs_cache_lookup(struct vop_lookup_args *ap)
{
	struct componentname *cnp = ap->a_cnp;

	if (ap->a_dvp->v_type != VDIR)
		return (ENOTDIR);
	if ((cnp->cn_flags & ISLASTCN) &&
	    (ap->a_dvp->v_mount->mnt_flag & MNT_RDONLY) &&
	    (cnp->cn_nameiop == DELETE || cnp->cn_nameiop == RENAME))
		return (EROFS);
	return (VOP_CACHEDLOOKUP(ap->a_dvp, ap->a_vpp, cnp));
}

void
cache_vnode_init(struct vnode *vp)
{

	LIST_INIT(&vp->v_cache_src);
	TAILQ_INIT(&vp->v_cache_dst);
	vp->v_cache_dd = NULL;
}

void
cache_changesize(u_long newmaxvnodes __unused)
{
}

void
cache_enter_time(struct vnode *dvp __unused, struct vnode *vp __unused,
    struct componentname *cnp __unused, struct timespec *tsp __unused,
    struct timespec *dtsp __unused)
{
}

void
cache_purge(struct vnode *vp __unused)
{
}

void
cache_purge_vgone(struct vnode *vp __unused)
{
}

void
cache_purge_negative(struct vnode *vp __unused)
{
}

void
cache_vop_rename(struct vnode *fdvp __unused, struct vnode *fvp __unused,
    struct vnode *tdvp __unused, struct vnode *tvp __unused,
    struct componentname *fcnp __unused, struct componentname *tcnp __unused)
{
}

void
cache_vop_rmdir(struct vnode *dvp __unused, struct vnode *vp __unused)
{
}

void
cache_vop_vector_register(struct vop_vector *v __unused)
{
}

int
vn_fullpath(struct vnode *vp __unused, char **retbuf __unused,
    char **freebuf __unused)
{

	return (ENOENT);
}

struct vnode *
vn_dir_dd_ino(struct vnode *vp __unused)
{

	return (NULL);
}

int
vn_path_to_global_path(struct thread *td __unused, struct vnode *vp __unused,
    char *path __unused, u_int pathlen __unused)
{

	return (ENOENT);
}

int
vn_path_to_global_path_hardlink(struct thread *td __unused,
    struct vnode *vp __unused, struct vnode *dvp __unused,
    char *path __unused, u_int pathlen __unused,
    const char *leaf_name __unused, size_t leaf_length __unused)
{

	return (ENOENT);
}

void
mountcheckdirs(struct vnode *olddp __unused, struct vnode *newdp __unused)
{
}
