/*
 * libfbsdvfs: the requests of VFS (fbsdvfs_host.h).
 *
 * This file does what sys/kern/vfs_mount.c and sys/kern/vfs_syscalls.c do
 * for the system calls of FreeBSD: it finds the vnodes, locks them in the
 * correct order and calls the vnode operations. All the functions except
 * the mount and the unmount can run in many threads at the same time: the
 * locks of the vnodes and of the buffers protect the data.
 *
 * VFS knows a file by its inode number. Each reference of VFS to a file is a
 * reference (v_usecount) of its vnode, thus the vnode stays in memory. The
 * table of the held files gives the vnode for the number.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/dirent.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/lockmgr.h>
#include <sys/malloc.h>
#include <sys/mount.h>
#include <sys/mutex.h>
#include <sys/namei.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/vnode.h>

#include "fbsdvfs_host.h"
#include "fbsdkpi_copy.h"
#include "vfsshim.h"

static MALLOC_DEFINE(M_FBSDVFS, "fbsdvfs", "file system server");

static struct mount *srv_mounts[FBSDVFS_MOUNTS];

/* The number of the mount of a file, and the mount. */
#define INO_MNT(ino)	((u_int)((ino) >> FBSDVFS_INO_BITS))
#define INO_MOUNT(ino)	(srv_mounts[INO_MNT(ino)])

/*
 * The vnode of the disk. A file system finds it with namei(9), and makes its
 * own vnode for the I/O (mntfs_allocvp()).
 */
static struct cdevsw disk_cdevsw = {
	.d_version =	D_VERSION,
	.d_name =	"disk",
	.d_flags =	D_DISK,
};

static struct vop_vector disk_vnodeops = {
	.vop_default =	&default_vnodeops,
	.vop_access =	VOP_NULL,
	.vop_fsync =	VOP_NULL,
	.vop_inactive =	VOP_NULL,
	.vop_reclaim =	VOP_NULL,
};
VFS_VOP_VECTOR_REGISTER(disk_vnodeops);

static int
disk_init(const char *name)
{
	struct vnode *vp;
	struct cdev *dev;
	int error;

	if (fbsdvfs_disk_vnode != NULL)
		return (0);
	dev = make_dev(&disk_cdevsw, 0, 0, 0, 0600, "%s", name);
	if (dev == NULL)
		return (ENOMEM);
	dev->si_iosize_max = maxphys;
	error = getnewvnode("disk", NULL, &disk_vnodeops, &vp);
	if (error != 0)
		return (error);
	vp->v_type = VCHR;
	dev_ref(dev);
	vp->v_rdev = dev;
	vn_lock(vp, LK_EXCLUSIVE | LK_RETRY);
	vn_set_state(vp, VSTATE_CONSTRUCTED);
	VOP_UNLOCK(vp);
	fbsdvfs_disk_vnode = vp;
	return (0);
}

/* The threads of the host part get the credential of the superuser. */
static struct thread *
srv_enter(void)
{
	struct thread *td = curthread;

	if (td->td_ucred == NULL)
		fbsdvfs_thread_init();
	return (td);
}

static void
srv_pool(void *arg __unused)
{

	srv_enter();
	fbsdvfs_host_pool();
}

void
fbsdvfs_pool_start(int n)
{
	int error, i;

	for (i = 0; i < n; i++)
		if ((error = kthread_add(srv_pool, NULL, NULL, NULL, 0, 0,
		    "vfspool%d", i)) != 0)
			panic("fbsdvfs_pool_start: no thread: %d", error);
}

/*
 * The held files: the files to which VFS has references. VFS_VGET(9) cannot
 * replace this table: ZFS refuses files without a name, which can be open,
 * and the directories in ".zfs".
 */
#define HELD_BUCKETS	1024		/* a power of 2 */

struct held {
	LIST_ENTRY(held)	link;
	unsigned long long	ino;
	struct vnode		*vp;
	u_int			count;	/* the references of VFS */
};

static struct held_bucket {
	struct mtx		lock;
	LIST_HEAD(, held)	files;
} held_table[HELD_BUCKETS];

static void
held_init(void *arg __unused)
{
	int i;

	for (i = 0; i < HELD_BUCKETS; i++) {
		mtx_init(&held_table[i].lock, "held files", NULL, MTX_DEF);
		LIST_INIT(&held_table[i].files);
	}
}
SYSINIT(fbsdvfs_held, SI_SUB_VFS, SI_ORDER_FIRST, held_init, NULL);

static struct held_bucket *
held_bucket(unsigned long long ino)
{

	return (&held_table[ino & (HELD_BUCKETS - 1)]);
}

static struct held *
held_find(struct held_bucket *hb, unsigned long long ino)
{
	struct held *h;

	mtx_assert(&hb->lock, MA_OWNED);
	LIST_FOREACH(h, &hb->files, link)
		if (h->ino == ino)
			break;
	return (h);
}

/*
 * Give the caller's reference of a vnode to VFS.
 */
static void
srv_hold(struct vnode *vp, unsigned long long ino)
{
	struct held_bucket *hb = held_bucket(ino);
	struct held *h, *new;
	struct vnode *old = NULL;
	u_int i, n = 0;

	new = malloc(sizeof(*new), M_FBSDVFS, M_WAITOK);
	mtx_lock(&hb->lock);
	if ((h = held_find(hb, ino)) == NULL) {
		h = new;
		new = NULL;
		h->ino = ino;
		h->vp = vp;
		h->count = 0;
		LIST_INSERT_HEAD(&hb->files, h, link);
	} else if (h->vp != vp) {
		/*
		 * A rollback of a ZFS dataset removed the held file, and a
		 * new file has its number. VFS cannot see the difference:
		 * its references go to the new file.
		 */
		old = h->vp;
		n = h->count;
		for (i = 0; i < n; i++)
			vref(vp);
		h->vp = vp;
	}
	h->count++;
	mtx_unlock(&hb->lock);
	for (i = 0; i < n; i++)
		vrele(old);
	free(new, M_FBSDVFS);
}

/* Get the vnode of a file with a new reference, or NULL. */
static struct vnode *
srv_ref(unsigned long long ino)
{
	struct held_bucket *hb = held_bucket(ino);
	struct held *h;
	struct vnode *vp = NULL;

	mtx_lock(&hb->lock);
	if ((h = held_find(hb, ino)) != NULL) {
		vp = h->vp;
		vref(vp);
	}
	mtx_unlock(&hb->lock);
	return (vp);
}

/* Drop all the references of VFS to a mount. Return the number of files. */
static int
srv_drop_all(u_int mnt)
{
	struct held_bucket *hb;
	struct held *h;
	int n = 0;

	for (hb = held_table; hb < &held_table[HELD_BUCKETS]; hb++)
		for (;;) {
			mtx_lock(&hb->lock);
			LIST_FOREACH(h, &hb->files, link)
				if (INO_MNT(h->ino) == mnt)
					break;
			if (h != NULL)
				LIST_REMOVE(h, link);
			mtx_unlock(&hb->lock);
			if (h == NULL)
				break;
			while (h->count-- > 0)
				vrele(h->vp);
			free(h, M_FBSDVFS);
			n++;
		}
	return (n);
}

static int
srv_vget(unsigned long long ino, int lkflags, struct vnode **vpp)
{
	int error;

	if ((*vpp = srv_ref(ino)) == NULL)
		return (EINVAL);
	if ((error = vn_lock(*vpp, lkflags)) != 0) {
		vrele(*vpp);
		*vpp = NULL;
	}
	return (error);
}

/* Get the attributes of a file of the mount 'mnt'. */
static int
srv_attr(struct vnode *vp, u_int mnt, struct fbsdvfs_attr *attr)
{
	struct vattr va;
	int error;

	if ((error = VOP_GETATTR(vp, &va, curthread->td_ucred)) != 0)
		return (error);
	if (va.va_fileid >> FBSDVFS_INO_BITS != 0)
		return (EOVERFLOW);
	bzero(attr, sizeof(*attr));
	attr->ino = (uint64_t)mnt << FBSDVFS_INO_BITS | va.va_fileid;
	attr->mode = va.va_mode | VTTOIF(va.va_type);
	attr->nlink = va.va_nlink;
	attr->uid = va.va_uid;
	attr->gid = va.va_gid;
	if (va.va_type == VBLK || va.va_type == VCHR)
		attr->rdev = va.va_rdev;
	attr->size = va.va_size;
	attr->blocks = va.va_bytes / DEV_BSIZE;
	attr->blksize = va.va_blocksize;
	attr->flags = va.va_flags;
	attr->gen = va.va_gen;
	attr->atime = va.va_atime.tv_sec;
	attr->atimensec = va.va_atime.tv_nsec;
	attr->mtime = va.va_mtime.tv_sec;
	attr->mtimensec = va.va_mtime.tv_nsec;
	attr->ctime = va.va_ctime.tv_sec;
	attr->ctimensec = va.va_ctime.tv_nsec;
	attr->birthtime = va.va_birthtime.tv_sec;
	attr->birthtimensec = va.va_birthtime.tv_nsec;
	return (0);
}

/*
 * Mount and unmount (vfs_domount_first()).
 */
static void
opt_add(struct vfsoptlist *opts, const char *name, void *value, int len)
{
	struct vfsopt *opt;

	opt = malloc(sizeof(*opt), M_MOUNT, M_WAITOK | M_ZERO);
	opt->name = strdup(name, M_MOUNT);
	opt->pos = -1;
	opt->len = len;
	if (len > 0) {
		opt->value = malloc(len, M_MOUNT, M_WAITOK);
		memcpy(opt->value, value, len);
	}
	TAILQ_INSERT_TAIL(opts, opt, link);
}

int
fbsdvfs_mount(unsigned int mnt, const char *fstype, const char *dev,
    const char *on, int rdonly, struct fbsdvfs_attr *root)
{
	char errmsg[256];
	struct thread *td = srv_enter();
	struct vfsoptlist *opts;
	struct vfsconf *vfsp;
	struct mount *mp;
	struct vnode *rootvp;
	const char *from;
	char *msg;
	int error, len;

	if (srv_mounts[mnt] != NULL)
		return (EBUSY);
	if ((vfsp = vfs_byname(fstype)) == NULL)
		return (ENODEV);
	if (dev != NULL && (error = disk_init(dev)) != 0)
		return (error);
	from = dev != NULL ? dev : on;

	opts = malloc(sizeof(*opts), M_MOUNT, M_WAITOK);
	TAILQ_INIT(opts);
	bzero(errmsg, sizeof(errmsg));
	opt_add(opts, "from", __DECONST(char *, from), strlen(from) + 1);
	opt_add(opts, "errmsg", errmsg, sizeof(errmsg));
	if (rdonly)
		opt_add(opts, "ro", NULL, 0);

	mp = vfs_mount_alloc(NULL, vfsp, on, td->td_ucred);
	mp->mnt_optnew = opts;
	mp->mnt_flag = rdonly ? MNT_RDONLY : 0;
	if ((error = VFS_MOUNT(mp)) != 0) {
		if (vfs_getopt(opts, "errmsg", (void **)&msg, &len) == 0 &&
		    msg[0] != '\0')
			printf("%s: %s\n", fstype, msg);
		goto fail;
	}
	if ((error = VFS_STATFS(mp, &mp->mnt_stat)) != 0 ||
	    (error = VFS_ROOT(mp, LK_EXCLUSIVE, &rootvp)) != 0) {
		vn_start_write(NULL, &mp, V_WAIT);
		MNT_ILOCK(mp);
		mp->mnt_kern_flag |= MNTK_UNMOUNT | MNTK_UNMOUNTF;
		MNT_IUNLOCK(mp);
		(void)VFS_UNMOUNT(mp, MNT_FORCE);
		vn_finished_write(mp);
		goto fail;
	}
	if ((error = srv_attr(rootvp, mnt, root)) != 0)
		panic("fbsdvfs_mount: no attributes of the root: %d", error);
	VOP_UNLOCK(rootvp);
	srv_hold(rootvp, root->ino);

	mp->mnt_opt = mp->mnt_optnew;
	mp->mnt_optnew = NULL;
	mtx_lock(&mountlist_mtx);
	TAILQ_INSERT_TAIL(&mountlist, mp, mnt_list);
	mtx_unlock(&mountlist_mtx);
	if ((mp->mnt_flag & MNT_RDONLY) == 0)
		vfs_allocate_syncvnode(mp);
	vfs_op_exit(mp);
	vfs_unbusy(mp);
	srv_mounts[mnt] = mp;
	return (0);

fail:
	vfs_unbusy(mp);
	mp->mnt_optnew = NULL;
	vfs_mount_destroy(mp);
	vfs_freeopts(opts);
	return (error);
}

int
fbsdvfs_unmount(unsigned int mnt)
{
	struct thread *td = srv_enter();
	struct mount *mp = srv_mounts[mnt];
	int error;

	if (mp == NULL)
		return (EINVAL);
	/* VFS has a reference to the root directory only. */
	if (srv_drop_all(mnt) > 1)
		printf("%s: files are in use at the unmount\n",
		    mp->mnt_stat.f_mntonname);
	vfs_ref(mp);
	error = dounmount(mp, 0, td);
	if (error == EBUSY) {
		vfs_ref(mp);
		error = dounmount(mp, MNT_FORCE, td);
	}
	if (error == 0)
		srv_mounts[mnt] = NULL;
	return (error);
}

/*
 * The disk of the file system is gone (ENXIO): ffs_fsfail_cleanup_locked()
 * calls this function in place of dounmount() (see the Makefile of ufs). An
 * unmount in this process does not tell VFS, and the next request of VFS then
 * finds no file system. Thus the file system stays mounted: the FreeBSD code
 * ignores the errors of the disk from now on, the requests give errors, and
 * VFS does the unmount.
 */
int
fbsdvfs_fsfail_unmount(struct mount *mp, uint64_t flags __unused,
    struct thread *td __unused)
{

	printf("%s: the disk is gone; unmount the file system\n",
	    mp->mnt_stat.f_mntonname);
	vfs_rel(mp);
	return (0);
}

int
fbsdvfs_statfs(unsigned int mnt, struct fbsdvfs_statfs *st)
{
	struct mount *mp = srv_mounts[mnt];
	struct statfs *sb;
	int error;

	srv_enter();
	sb = malloc(sizeof(*sb), M_FBSDVFS, M_WAITOK);
	*sb = mp->mnt_stat;
	if ((error = VFS_STATFS(mp, sb)) == 0) {
		st->bsize = sb->f_bsize;
		st->iosize = sb->f_iosize;
		st->blocks = sb->f_blocks;
		st->bfree = sb->f_bfree;
		st->bavail = sb->f_bavail;
		st->files = sb->f_files;
		st->ffree = sb->f_ffree;
		st->namemax = NAME_MAX;
		st->fsid[0] = sb->f_fsid.val[0];
		st->fsid[1] = sb->f_fsid.val[1];
	}
	free(sb, M_FBSDVFS);
	return (error);
}

/* The data is on the disk when the function returns: VFS also sends this
 * request for fsync(2).
 */
void
fbsdvfs_sync(unsigned int mnt)
{
	struct mount *mp = srv_mounts[mnt];
	int error, save;

	srv_enter();
	if (mp == NULL || (mp->mnt_flag & MNT_RDONLY) != 0)
		return;
	if (vn_start_write(NULL, &mp, V_WAIT) != 0)
		return;
	save = curthread_pflags_set(TDP_SYNCIO);
	error = VFS_SYNC(mp, MNT_WAIT);
	curthread_pflags_restore(save);
	vn_finished_write(mp);
	if (error == 0)
		error = fbsdvfs_disk_vnode == NULL ? 0 :
		    fbsdvfs_host_disk_flush();
	if (error != 0)
		printf("%s: sync: error %d\n", mp->mnt_stat.f_mntonname,
		    error);
}

/*
 * Names.
 */
static void
srv_cn_init(struct componentname *cn, enum nameiop op, uint64_t flags,
    int lkflags, const char *name, struct ucred *cred)
{

	bzero(cn, sizeof(*cn));
	cn->cn_nameiop = op;
	cn->cn_flags = flags | ISLASTCN;
	cn->cn_lkflags = lkflags;
	cn->cn_cred = cred;
	cn->cn_pnbuf = cn->cn_nameptr = __DECONST(char *, name);
	cn->cn_namelen = strlen(name);
	if (strcmp(name, "..") == 0)
		cn->cn_flags |= ISDOTDOT;
}

/*
 * Look up a name in the locked directory 'dvp'. Give the vnode with a
 * reference and a lock, as in namei(9) with LOCKPARENT and LOCKLEAF: for the
 * name ".", it is 'dvp' itself.
 */
static int
srv_lookup(struct vnode *dvp, struct vnode **vpp, struct componentname *cn)
{

	int error;

	*vpp = NULL;
	if (dvp->v_type != VDIR)
		return (ENOTDIR);
	if (cn->cn_namelen > NAME_MAX)
		return (ENAMETOOLONG);
	/*
	 * namei(9) gives "." from the name cache (vfs_cache_lookup()), without
	 * VOP_LOOKUP(), which reads the directory. Each lookup of VFS starts
	 * with ".", also when the disk is gone and the unmount needs it.
	 */
	if (cn->cn_nameiop == LOOKUP && cn->cn_namelen == 1 &&
	    cn->cn_nameptr[0] == '.') {
		if ((error = VOP_ACCESS(dvp, VEXEC, cn->cn_cred,
		    curthread)) != 0)
			return (error);
		vref(dvp);
		*vpp = dvp;
		return (0);
	}
	return (VOP_LOOKUP(dvp, vpp, cn));
}

/* Release what srv_lookup() gave: the vnode (or NULL) and the directory. */
static void
srv_put2(struct vnode *dvp, struct vnode *vp)
{

	if (vp == dvp)
		vrele(vp);
	else if (vp != NULL)
		vput(vp);
	vput(dvp);
}

int
fbsdvfs_lookup(unsigned long long dir, const char *name,
    struct fbsdvfs_attr *attr)
{
	struct componentname cn;
	struct vnode *dvp, *vp;
	int error;

	srv_enter();
	if ((error = srv_vget(dir, LK_SHARED, &dvp)) != 0)
		return (error);
	srv_cn_init(&cn, LOOKUP, LOCKPARENT | LOCKLEAF, LK_SHARED, name,
	    curthread->td_ucred);
	if ((error = srv_lookup(dvp, &vp, &cn)) != 0) {
		vput(dvp);
		return (error);
	}
	error = srv_attr(vp, INO_MNT(dir), attr);
	if (error != 0) {
		srv_put2(dvp, vp);
		return (error);
	}
	if (vp != dvp)
		VOP_UNLOCK(vp);
	srv_hold(vp, attr->ino);
	vput(dvp);
	return (0);
}

int
fbsdvfs_put(unsigned long long ino, unsigned int count, unsigned int *left)
{
	struct held_bucket *hb = held_bucket(ino);
	struct held *h;
	struct vnode *vp;

	srv_enter();
	mtx_lock(&hb->lock);
	if ((h = held_find(hb, ino)) == NULL || h->count < count) {
		mtx_unlock(&hb->lock);
		return (EINVAL);
	}
	vp = h->vp;
	h->count -= count;
	*left = h->count;
	if (h->count == 0)
		LIST_REMOVE(h, link);
	else
		h = NULL;
	mtx_unlock(&hb->lock);
	free(h, M_FBSDVFS);
	while (count-- > 0)
		vrele(vp);
	return (0);
}

int
fbsdvfs_getattr(unsigned long long ino, struct fbsdvfs_attr *attr)
{
	struct vnode *vp;
	int error;

	srv_enter();
	if ((error = srv_vget(ino, LK_SHARED, &vp)) != 0)
		return (error);
	error = srv_attr(vp, INO_MNT(ino), attr);
	vput(vp);
	return (error);
}

/*
 * Make a file, a directory, a device or a symbolic link. With 'attr', give
 * the attributes and keep a reference for VFS.
 */
static int
srv_make(unsigned long long dir, const char *name, unsigned int mode,
    unsigned long long rdev, const char *target,
    const struct fbsdvfs_cred *fcred, struct fbsdvfs_attr *attr)
{
	struct componentname cn;
	struct vattr va;
	struct vnode *dvp, *vp;
	struct mount *mp = INO_MOUNT(dir);
	struct ucred *cred;
	__enum_uint8(vtype) type = IFTOVT(mode);
	int error, error2;

	srv_enter();
	cred = fbsdvfs_crget(fcred->uid, fcred->gid);
again:
	bwillwrite();
	if ((error = vn_start_write(NULL, &mp, V_WAIT)) != 0)
		goto out;
	if ((error = srv_vget(dir, LK_EXCLUSIVE, &dvp)) != 0)
		goto out_write;
	srv_cn_init(&cn, CREATE, LOCKPARENT | LOCKLEAF |
	    (type == VDIR ? WILLBEDIR : 0), LK_EXCLUSIVE, name, cred);
	error = srv_lookup(dvp, &vp, &cn);
	if (error == 0) {
		srv_put2(dvp, vp);
		error = EEXIST;
		goto out_write;
	}
	if (error != EJUSTRETURN) {
		vput(dvp);
		goto out_write;
	}
	VATTR_NULL(&va);
	va.va_type = type;
	va.va_mode = mode & ALLPERMS;
	switch (type) {
	case VDIR:
		error = VOP_MKDIR(dvp, &vp, &cn, &va);
		break;
	case VLNK:
		error = VOP_SYMLINK(dvp, &vp, &cn, &va, target);
		break;
	case VCHR:
	case VBLK:
		va.va_rdev = rdev;
		/* FALLTHROUGH */
	case VFIFO:
		error = VOP_MKNOD(dvp, &vp, &cn, &va);
		break;
	case VREG:
	case VSOCK:
		error = VOP_CREATE(dvp, &vp, &cn, &va);
		break;
	default:
		error = EINVAL;
	}
	if (error != 0) {
		VOP_VPUT_PAIR(dvp, NULL, true);
		goto out_write;
	}
	/*
	 * FreeBSD gives a new file the group of its directory. VFS gives the
	 * group of the process, or that of a directory with the set-group-ID
	 * bit. The change of the group clears the set-ID bits.
	 */
	error = VOP_GETATTR(vp, &va, cred);
	if (error == 0 && va.va_gid != fcred->gid) {
		VATTR_NULL(&va);
		va.va_gid = fcred->gid;
		error = VOP_SETATTR(vp, &va, cred);
	}
	if (error == 0 && (mode & (S_ISUID | S_ISGID)) != 0) {
		VATTR_NULL(&va);
		va.va_mode = mode & ALLPERMS;
		error = VOP_SETATTR(vp, &va, cred);
	}
	if (error == 0 && attr != NULL)
		error = srv_attr(vp, INO_MNT(dir), attr);
	error2 = VOP_VPUT_PAIR(dvp, &vp, false);
	if (error == 0)
		error = error2;
	if (error == 0 && attr != NULL) {
		VOP_UNLOCK(vp);
		srv_hold(vp, attr->ino);
	} else
		vput(vp);
out_write:
	vn_finished_write(mp);
	if (error == ERELOOKUP)
		goto again;
out:
	crfree(cred);
	return (error);
}

int
fbsdvfs_create(unsigned long long dir, const char *name, unsigned int mode,
    const struct fbsdvfs_cred *cred, struct fbsdvfs_attr *attr)
{

	return (srv_make(dir, name, mode, 0, NULL, cred, attr));
}

int
fbsdvfs_mknod(unsigned long long dir, const char *name, unsigned int mode,
    unsigned long long rdev, const struct fbsdvfs_cred *cred)
{

	return (srv_make(dir, name, mode, rdev, NULL, cred, NULL));
}

int
fbsdvfs_mkdir(unsigned long long dir, const char *name, unsigned int mode,
    const struct fbsdvfs_cred *cred)
{

	return (srv_make(dir, name, S_IFDIR | (mode & ALLPERMS), 0, NULL,
	    cred, NULL));
}

int
fbsdvfs_symlink(unsigned long long dir, const char *name, const char *target,
    const struct fbsdvfs_cred *cred)
{

	return (srv_make(dir, name, S_IFLNK | ACCESSPERMS, 0, target, cred,
	    NULL));
}

int
fbsdvfs_link(unsigned long long dir, const char *name, unsigned long long ino)
{
	struct componentname cn;
	struct vnode *dvp, *tvp, *vp;
	struct mount *mp = INO_MOUNT(dir);
	int error;

	srv_enter();
again:
	bwillwrite();
	if ((error = vn_start_write(NULL, &mp, V_WAIT)) != 0)
		return (error);
	if ((vp = srv_ref(ino)) == NULL) {
		error = EINVAL;
		goto out;
	}
	if (vp->v_type == VDIR) {
		vrele(vp);
		error = EPERM;
		goto out;
	}
	if ((error = srv_vget(dir, LK_EXCLUSIVE, &dvp)) != 0) {
		vrele(vp);
		goto out;
	}
	srv_cn_init(&cn, CREATE, LOCKPARENT, LK_EXCLUSIVE, name,
	    curthread->td_ucred);
	error = srv_lookup(dvp, &tvp, &cn);
	if (error == 0) {
		srv_put2(dvp, tvp);
		vrele(vp);
		error = EEXIST;
	} else if (error != EJUSTRETURN) {
		vput(dvp);
		vrele(vp);
	} else {
		/* The order of the locks is a directory, then its files. */
		error = vn_lock(vp, LK_EXCLUSIVE);
		if (error == 0) {
			error = VOP_LINK(dvp, vp, &cn);
			VOP_VPUT_PAIR(dvp, &vp, true);
		} else {
			vput(dvp);
			vrele(vp);
		}
	}
out:
	vn_finished_write(mp);
	if (error == ERELOOKUP)
		goto again;
	return (error);
}

static int
srv_remove(unsigned long long dir, const char *name, bool isdir)
{
	struct componentname cn;
	struct vnode *dvp, *vp;
	struct mount *mp = INO_MOUNT(dir);
	int error;

	srv_enter();
again:
	bwillwrite();
	if ((error = vn_start_write(NULL, &mp, V_WAIT)) != 0)
		return (error);
	if ((error = srv_vget(dir, LK_EXCLUSIVE, &dvp)) != 0)
		goto out;
	srv_cn_init(&cn, DELETE, LOCKPARENT | LOCKLEAF, LK_EXCLUSIVE, name,
	    curthread->td_ucred);
	if ((error = srv_lookup(dvp, &vp, &cn)) != 0) {
		vput(dvp);
		goto out;
	}
	if (vp == dvp)
		error = EINVAL;			/* "." */
	else if ((vp->v_vflag & VV_ROOT) != 0)
		error = EBUSY;
	else if (isdir && vp->v_type != VDIR)
		error = ENOTDIR;
	else if (!isdir && vp->v_type == VDIR)
		error = EPERM;
	if (error != 0) {
		srv_put2(dvp, vp);
		goto out;
	}
	if (isdir)
		error = VOP_RMDIR(dvp, vp, &cn);
	else
		error = VOP_REMOVE(dvp, vp, &cn);
	VOP_VPUT_PAIR(dvp, &vp, true);
out:
	vn_finished_write(mp);
	if (error == ERELOOKUP)
		goto again;
	return (error);
}

int
fbsdvfs_remove(unsigned long long dir, const char *name)
{

	return (srv_remove(dir, name, false));
}

int
fbsdvfs_rmdir(unsigned long long dir, const char *name)
{

	return (srv_remove(dir, name, true));
}

/*
 * Rename (kern_renameat()). mnt_renamelock lets one rename run at a time,
 * and it comes before the locks of the vnodes. VOP_RENAME(9) wants the
 * source directory and the source without locks, and the target directory and
 * the target with locks; it releases all of them.
 */
int
fbsdvfs_rename(unsigned long long fdir, const char *fname,
    unsigned long long tdir, const char *tname)
{
	struct componentname fcn, tcn;
	struct vnode *fdvp, *fvp, *tdvp, *tvp;
	struct mount *mp = INO_MOUNT(fdir);
	int error;

	srv_enter();
again:
	bwillwrite();
	if ((error = vn_start_write(NULL, &mp, V_WAIT)) != 0)
		return (error);
	lockmgr(&mp->mnt_renamelock, LK_EXCLUSIVE, NULL);

	if ((error = srv_vget(fdir, LK_EXCLUSIVE, &fdvp)) != 0)
		goto out;
	srv_cn_init(&fcn, DELETE, WANTPARENT, LK_EXCLUSIVE, fname,
	    curthread->td_ucred);
	if ((error = srv_lookup(fdvp, &fvp, &fcn)) != 0) {
		vput(fdvp);
		goto out;
	}
	if (fvp != fdvp)
		VOP_UNLOCK(fvp);
	VOP_UNLOCK(fdvp);

	if ((error = srv_vget(tdir, LK_EXCLUSIVE, &tdvp)) != 0)
		goto out_from;
	srv_cn_init(&tcn, RENAME, LOCKPARENT | LOCKLEAF |
	    (fvp->v_type == VDIR ? WILLBEDIR : 0), LK_EXCLUSIVE, tname,
	    curthread->td_ucred);
	error = srv_lookup(tdvp, &tvp, &tcn);
	if (error != 0 && error != EJUSTRETURN) {
		if (error == EISDIR && fvp->v_type == VDIR)
			error = EINVAL;
		vput(tdvp);
		goto out_from;
	}
	error = 0;
	if (tvp != NULL && fvp->v_type == VDIR && tvp->v_type != VDIR)
		error = ENOTDIR;
	else if (tvp != NULL && fvp->v_type != VDIR && tvp->v_type == VDIR)
		error = EISDIR;
	else if (fvp == tdvp || fvp == fdvp)
		error = EINVAL;
	else if (fvp == tvp)
		error = EJUSTRETURN;	/* links to one file: no change */
	if (error != 0) {
		srv_put2(tdvp, tvp);
		if (error == EJUSTRETURN)
			error = 0;
		goto out_from;
	}
	error = VOP_RENAME(fdvp, fvp, &fcn, tdvp, tvp, &tcn, 0);
	goto out;

out_from:
	vrele(fdvp);
	vrele(fvp);
out:
	lockmgr(&mp->mnt_renamelock, LK_RELEASE, NULL);
	vn_finished_write(mp);
	if (error == ERELOOKUP)
		goto again;
	return (error);
}

/*
 * Data. The copies of a request go through the host part: 'copy_cookie' is
 * the request of the thread, and an address of the user is an offset in the
 * data of the request.
 */
static __thread void *copy_cookie;

static int
srv_copy(const void *uaddr, void *kaddr, unsigned long len, int to)
{

	if (copy_cookie == NULL)
		return (EFAULT);
	return (fbsdvfs_host_copy(copy_cookie, (uintptr_t)uaddr, kaddr, len,
	    to));
}

static void
srv_copy_init(void *arg __unused)
{

	fbsdkpi_user_copy = srv_copy;
}
SYSINIT(fbsdvfs_copy, SI_SUB_VFS, SI_ORDER_FIRST, srv_copy_init, NULL);

/*
 * The sequential access of files: the file system reads ahead for a
 * sequential reader. FreeBSD keeps this state in the open file, which only
 * VFS knows here. Thus a table has the last access of the files. A wrong
 * entry (two threads can change an entry at the same time) only makes a
 * read-ahead too large or too small.
 */
#define SEQ_ENTRIES	256		/* a power of 2 */
#define SEQ_MAX		IO_SEQMAX

static struct seq_entry {
	unsigned long long	ino;
	long long		next;	/* the end of the last access */
	int			count;
} seq_table[SEQ_ENTRIES];

static int
srv_seq(unsigned long long ino, long long off, unsigned long len)
{
	struct seq_entry *se = &seq_table[ino & (SEQ_ENTRIES - 1)];
	int count;

	if ((se->ino == ino && se->next == off) || off == 0) {
		count = off == 0 ? 1 : se->count;
		count = imin(count + (int)lmin(howmany(len, 16384), SEQ_MAX),
		    SEQ_MAX);
	} else
		count = 0;
	se->ino = ino;
	se->next = off + len;
	se->count = count;
	return (count << IO_SEQSHIFT);
}

static void
srv_uio(struct uio *uio, struct iovec *iov, void *base, unsigned long len,
    long long off, enum uio_seg seg, enum uio_rw rw)
{

	iov->iov_base = base;
	iov->iov_len = len;
	uio->uio_iov = iov;
	uio->uio_iovcnt = 1;
	uio->uio_offset = off;
	uio->uio_resid = len;
	uio->uio_segflg = seg;
	uio->uio_rw = rw;
	uio->uio_td = curthread;
}

long
fbsdvfs_read(unsigned long long ino, void *cookie, unsigned long len,
    long long off)
{
	struct iovec iov;
	struct uio uio;
	struct vnode *vp;
	int error;

	srv_enter();
	if ((error = srv_vget(ino, LK_SHARED, &vp)) != 0)
		return (-error);
	srv_uio(&uio, &iov, NULL, len, off, UIO_USERSPACE, UIO_READ);
	copy_cookie = cookie;
	error = VOP_READ(vp, &uio, srv_seq(ino, off, len),
	    curthread->td_ucred);
	copy_cookie = NULL;
	vput(vp);
	if (error != 0 && uio.uio_resid == (ssize_t)len)
		return (-error);
	return (len - uio.uio_resid);
}

long
fbsdvfs_write(unsigned long long ino, void *cookie, unsigned long len,
    long long off)
{
	struct iovec iov;
	struct uio uio;
	struct vnode *vp;
	struct mount *mp = INO_MOUNT(ino);
	int error;

	srv_enter();
	bwillwrite();
	if ((error = vn_start_write(NULL, &mp, V_WAIT)) != 0)
		return (-error);
	if ((error = srv_vget(ino, LK_EXCLUSIVE, &vp)) != 0) {
		vn_finished_write(mp);
		return (-error);
	}
	srv_uio(&uio, &iov, NULL, len, off, UIO_USERSPACE, UIO_WRITE);
	copy_cookie = cookie;
	error = VOP_WRITE(vp, &uio, srv_seq(ino, off, len),
	    curthread->td_ucred);
	copy_cookie = NULL;
	vput(vp);
	vn_finished_write(mp);
	if (error != 0 && uio.uio_resid == (ssize_t)len)
		return (-error);
	return (len - uio.uio_resid);
}

long
fbsdvfs_readlink(unsigned long long ino, char *buf, unsigned long len)
{
	struct iovec iov;
	struct uio uio;
	struct vnode *vp;
	int error;

	srv_enter();
	if ((error = srv_vget(ino, LK_SHARED, &vp)) != 0)
		return (-error);
	if (vp->v_type != VLNK)
		error = EINVAL;
	else {
		srv_uio(&uio, &iov, buf, len, 0, UIO_SYSSPACE, UIO_READ);
		error = VOP_READLINK(vp, &uio, curthread->td_ucred);
	}
	vput(vp);
	return (error != 0 ? -error : (long)(len - uio.uio_resid));
}

#define DIR_BUFSIZE	8192

int
fbsdvfs_readdir(unsigned long long ino, long long *off,
    int (*add)(void *arg, unsigned long long ino, const char *name,
    unsigned int namelen, unsigned int type), void *arg)
{
	struct dirent *dp;
	struct iovec iov;
	struct uio uio;
	struct vnode *vp;
	char *buf, *end;
	long long pos = *off;
	int eof, error;

	srv_enter();
	if ((error = srv_vget(ino, LK_SHARED, &vp)) != 0)
		return (error);
	if (vp->v_type != VDIR) {
		vput(vp);
		return (ENOTDIR);
	}
	buf = malloc(DIR_BUFSIZE, M_FBSDVFS, M_WAITOK);
	for (;;) {
		eof = 0;
		srv_uio(&uio, &iov, buf, DIR_BUFSIZE, pos, UIO_SYSSPACE,
		    UIO_READ);
		error = VOP_READDIR(vp, &uio, curthread->td_ucred, &eof, NULL,
		    NULL);
		if (error != 0)
			break;
		end = buf + DIR_BUFSIZE - uio.uio_resid;
		if (end == buf)
			break;			/* the end */
		for (dp = (struct dirent *)buf; (char *)dp < end;
		    dp = (struct dirent *)((char *)dp + dp->d_reclen)) {
			if (dp->d_fileno != 0 && !add(arg, dp->d_fileno,
			    dp->d_name, dp->d_namlen, dp->d_type))
				goto out;
			pos = dp->d_off;
		}
		pos = uio.uio_offset;
		if (eof)
			break;
	}
out:
	free(buf, M_FBSDVFS);
	vput(vp);
	*off = pos;
	return (error);
}

/*
 * Attributes.
 */
static int
srv_setattr(unsigned long long ino, struct vattr *va)
{
	struct vnode *vp;
	struct mount *mp = INO_MOUNT(ino);
	int error;

	do {
		if ((error = vn_start_write(NULL, &mp, V_WAIT)) != 0)
			return (error);
		if ((error = srv_vget(ino, LK_EXCLUSIVE, &vp)) == 0) {
			error = VOP_SETATTR(vp, va, curthread->td_ucred);
			vput(vp);
		}
		vn_finished_write(mp);
	} while (error == ERELOOKUP);
	return (error);
}

int
fbsdvfs_truncate(unsigned long long ino, long long size)
{
	struct vattr va;

	srv_enter();
	bwillwrite();
	VATTR_NULL(&va);
	va.va_size = size;
	return (srv_setattr(ino, &va));
}

int
fbsdvfs_zero(unsigned long long ino, long long start, long long end)
{
	struct vattr va;
	struct vnode *vp;
	off_t len, off = start;
	int error;

	srv_enter();
	bwillwrite();
	if ((vp = srv_ref(ino)) == NULL)
		return (EINVAL);
	vn_lock(vp, LK_SHARED | LK_RETRY);
	error = VOP_GETATTR(vp, &va, curthread->td_ucred);
	VOP_UNLOCK(vp);
	if (error == 0) {
		len = lmin(end, va.va_size) - start;
		if (len > 0)
			error = vn_deallocate(vp, &off, &len, 0, 0,
			    curthread->td_ucred, NOCRED);
	}
	vrele(vp);
	return (error);
}

int
fbsdvfs_chmod(unsigned long long ino, unsigned int mode)
{
	struct vattr va;

	srv_enter();
	VATTR_NULL(&va);
	va.va_mode = mode & ALLPERMS;
	return (srv_setattr(ino, &va));
}

int
fbsdvfs_chown(unsigned long long ino, unsigned int uid, unsigned int gid)
{
	struct vattr va;

	srv_enter();
	VATTR_NULL(&va);
	va.va_uid = uid;
	va.va_gid = gid;
	return (srv_setattr(ino, &va));
}

static void
srv_time(struct timespec *ts, long long sec, long nsec)
{

	if (nsec == FBSDVFS_TIME_NOW)
		vfs_timestamp(ts);
	else if (nsec != FBSDVFS_TIME_OMIT) {
		ts->tv_sec = sec;
		ts->tv_nsec = nsec;
	}
}

int
fbsdvfs_utimes(unsigned long long ino, long long asec, long ansec,
    long long msec, long mnsec)
{
	struct vattr va;

	srv_enter();
	VATTR_NULL(&va);
	srv_time(&va.va_atime, asec, ansec);
	srv_time(&va.va_mtime, msec, mnsec);
	return (srv_setattr(ino, &va));
}
