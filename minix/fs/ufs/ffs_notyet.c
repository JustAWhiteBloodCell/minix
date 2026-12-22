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
