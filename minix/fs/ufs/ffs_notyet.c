#include <sys/param.h>
#include <sys/systm.h>
#include <sys/buf.h>
#include <sys/mount.h>
#include <sys/vnode.h>

#include <ufs/ufs/quota.h>
#include <ufs/ufs/inode.h>
#include <ufs/ffs/fs.h>
#include <ufs/ffs/ffs_extern.h>

/*
 * The device of ffs_suspend.c, for growfs(8) on a file system in use.
 */
void
ffs_susp_initialize(void)
{
}

void
ffs_susp_uninitialize(void)
{
}

/*
 * Soft updates. The service does not have them: opt_ffs.h does not define
 * SOFTUPDATES, and the service writes the metadata synchronously. newfs(8)
 * of FreeBSD turns soft updates on by default (the flag FS_DOSOFTDEP). A
 * mount for writing clears this flag and the flag of the journal (FS_SUJ),
 * and the mount writes the superblock. Thus fsck_ffs(8) does the checks for
 * a file system without soft updates after a power cut: with the flag, fsck
 * -p expects only the damage that soft updates leave, and stops at the
 * damage of synchronous metadata ("UNEXPECTED SOFT UPDATE INCONSISTENCY").
 * ffs_vfsops.c calls this function in place of softdep_mount().
 */
int	ufs_softdep_mount(struct vnode *, struct mount *, struct fs *,
	    struct ucred *);

int
ufs_softdep_mount(struct vnode *devvp __unused, struct mount *mp __unused,
    struct fs *fs, struct ucred *cred __unused)
{

	fs->fs_flags &= ~(FS_DOSOFTDEP | FS_SUJ);
	return (0);
}
