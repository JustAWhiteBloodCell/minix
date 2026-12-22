/* The functions of MFS for VFS (mfs_table), which the threads of MFS call at the
 * same time.
 *
 * One lock (fsdriver_lock_shared(), fsdriver_lock_exclusive()) protects all state
 * of MFS and of its block cache:
 *
 *   - In exclusive mode, a function can do everything. All functions of the
 *     other files run in this mode, except the ones that this comment names.
 *   - In shared mode, a function uses only inodes and blocks that are in memory.
 *     It changes nothing except: the reference count of an inode
 *     (inode_ref_cached(), inode_unref_cached()), the marks that the access time
 *     of an inode needs an update, and the mark that a block is used
 *     (lmfs_find_cached()). It does not set 'err_code', and calls no function of
 *     libc that has state, for example printf().
 *
 * A read, a stat, a lookup and a putnode first try to do the request in shared
 * mode. If that is not possible, they do it from the start in exclusive mode.
 *
 * Between two functions of one request (a lookup of a path with more than one
 * name), the request has no lock. It has a reference to the directory, and VFS
 * does not change names of a mount point during a lookup.
 */

#include "fs.h"
#include <string.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include "buf.h"
#include "inode.h"
#include "super.h"

/* The request cannot be done in shared mode. This is not an error number. */
#define NOT_CACHED	(INT_MIN)

/*===========================================================================*
 *				find_data_cached			     *
 *===========================================================================*/
static struct buf *find_data_cached(struct inode *rip, off_t position)
{
/* Find the block at 'position' of an inode, if it is in memory. A hole gives NULL
 * too.
 */
  block_t b;

  if ((b = read_map(rip, position, CACHED)) == NO_BLOCK)
	return NULL;
  return lmfs_find_cached(rip->i_dev, b, rip->i_num,
	rounddown(position, rip->i_sp->s_block_size));
}

/*===========================================================================*
 *				read_cached				     *
 *===========================================================================*/
static ssize_t read_cached(ino_t ino_nr, struct fsdriver_data *data,
	size_t nrbytes, off_t position)
{
/* Read from a file whose blocks are in memory. */
  struct inode *rip;
  struct buf *bp;
  size_t block_size, off, chunk, done;
  off_t pos;
  int r;

  if ((rip = find_inode(fs_dev, ino_nr)) == NULL)
	return NOT_CACHED;
  block_size = rip->i_sp->s_block_size;
  if (position >= rip->i_size)
	nrbytes = 0;
  else if (nrbytes > (size_t) (rip->i_size - position))
	nrbytes = rip->i_size - position;

  /* First see if all blocks are there: a copy of a part is of no use. */
  if (nrbytes > block_size - position % block_size) {
	for (pos = rounddown(position, block_size);
	    pos < position + (off_t) nrbytes; pos += block_size)
		if (find_data_cached(rip, pos) == NULL)
			return NOT_CACHED;
  }

  for (done = 0; done < nrbytes; done += chunk) {
	pos = position + done;
	off = pos % block_size;
	chunk = MIN(block_size - off, nrbytes - done);
	if ((bp = find_data_cached(rip, pos)) == NULL)
		return NOT_CACHED;
	if ((r = fsdriver_copyout(data, done, b_data(bp) + off, chunk)) != OK)
		return r;
  }

  /* Write to the inode only if it is necessary: the readers of a file on
   * different CPUs use the same cache line.
   */
  if (rip->i_seek != NO_SEEK)
	rip->i_seek = NO_SEEK;
  if (!rip->i_sp->s_rd_only) {
	if (!(rip->i_update & ATIME))
		(void) __sync_fetch_and_or(&rip->i_update, ATIME);
	if (!(IN_ISDIRTY(rip)))
		IN_MARKDIRTY(rip);
  }
  return done;
}

static ssize_t par_read(ino_t ino_nr, struct fsdriver_data *data,
	size_t nrbytes, off_t position, int call)
{
  ssize_t r;

  fsdriver_lock_shared();
  r = read_cached(ino_nr, data, nrbytes, position);
  fsdriver_unlock();
  if (r != NOT_CACHED)
	return r;
  fsdriver_lock_exclusive();
  r = fs_readwrite(ino_nr, data, nrbytes, position, call);
  fsdriver_unlock();
  return r;
}

/*===========================================================================*
 *				lookup_cached				     *
 *===========================================================================*/
static int lookup_cached(ino_t dir_nr, const char *name,
	struct fsdriver_node *node, int *is_mountpt)
{
/* Look up a name in a directory whose blocks are in memory. */
  struct inode *dirp, *rip;
  struct direct *dp, *end;
  struct buf *bp;
  size_t block_size;
  off_t pos;

  if ((dirp = find_inode(fs_dev, dir_nr)) == NULL || name[0] == '\0' ||
      dirp->i_nlinks == NO_LINK || (dirp->i_mode & I_TYPE) != I_DIRECTORY)
	return NOT_CACHED;	/* fs_lookup() finds the error */

  block_size = dirp->i_sp->s_block_size;
  for (pos = 0; pos < dirp->i_size; pos += block_size) {
	if ((bp = find_data_cached(dirp, pos)) == NULL)
		return NOT_CACHED;
	dp = b_dir(bp);
	end = dp + MIN(block_size, (size_t) (dirp->i_size - pos)) /
	    DIR_ENTRY_SIZE;
	for (; dp < end; dp++) {
		if (dp->mfs_d_ino == NO_ENTRY || strncmp(dp->mfs_d_name, name,
		    sizeof(dp->mfs_d_name)) != 0)
			continue;
		rip = inode_ref_cached(conv4(dirp->i_sp->s_native,
		    (int) dp->mfs_d_ino));
		if (rip == NULL)
			return NOT_CACHED;
		inode_node(rip, node, is_mountpt);
		return OK;
	}
  }
  return ENOENT;
}

static int par_lookup(ino_t dir_nr, char *name, struct fsdriver_node *node,
	int *is_mountpt)
{
  int r;

  fsdriver_lock_shared();
  r = lookup_cached(dir_nr, name, node, is_mountpt);
  fsdriver_unlock();
  if (r != NOT_CACHED)
	return r;
  fsdriver_lock_exclusive();
  r = fs_lookup(dir_nr, name, node, is_mountpt);
  fsdriver_unlock();
  return r;
}

/*===========================================================================*
 *				par_putnode				     *
 *===========================================================================*/
static int par_putnode(ino_t ino_nr, unsigned int count)
{
  int r;

  fsdriver_lock_shared();
  r = inode_unref_cached(ino_nr, count);
  fsdriver_unlock();
  if (r)
	return OK;
  fsdriver_lock_exclusive();
  r = fs_putnode(ino_nr, count);
  fsdriver_unlock();
  return r;
}

/*===========================================================================*
 *				par_stat				     *
 *===========================================================================*/
static int par_stat(ino_t ino_nr, struct stat *statbuf)
{
  struct inode *rip;
  int r = NOT_CACHED;

  fsdriver_lock_shared();
  /* The times of the inode must be correct (update_times()). */
  if ((rip = find_inode(fs_dev, ino_nr)) != NULL && !rip->i_update) {
	stat_inode(rip, statbuf);
	r = OK;
  }
  fsdriver_unlock();
  if (r != NOT_CACHED)
	return r;
  fsdriver_lock_exclusive();
  r = fs_stat(ino_nr, statbuf);
  fsdriver_unlock();
  return r;
}

/*===========================================================================*
 *				the functions in exclusive mode		     *
 *===========================================================================*/
/* Define function par_NAME, which calls 'func' in exclusive mode. */
#define EXCLUSIVE(type, name, func, params, args)			\
static type par_##name params						\
{									\
  type r;								\
									\
  fsdriver_lock_exclusive();							\
  r = func args;							\
  fsdriver_unlock();								\
  return r;								\
}
#define EXCLUSIVE_VOID(name, func, params, args)			\
static void par_##name params						\
{									\
  fsdriver_lock_exclusive();							\
  func args;								\
  fsdriver_unlock();								\
}

EXCLUSIVE(int, mount, fs_mount, (dev_t dev, unsigned int flags,
	struct fsdriver_node *root, unsigned int *res_flags),
	(dev, flags, root, res_flags))
EXCLUSIVE_VOID(unmount, fs_unmount, (void), ())
EXCLUSIVE(ssize_t, readwrite, fs_readwrite, (ino_t ino,
	struct fsdriver_data *data, size_t bytes, off_t pos, int call),
	(ino, data, bytes, pos, call))
EXCLUSIVE(ssize_t, getdents, fs_getdents, (ino_t ino,
	struct fsdriver_data *data, size_t bytes, off_t *pos),
	(ino, data, bytes, pos))
EXCLUSIVE(int, trunc, fs_trunc, (ino_t ino, off_t start, off_t end),
	(ino, start, end))
EXCLUSIVE_VOID(seek, fs_seek, (ino_t ino), (ino))
EXCLUSIVE(int, create, fs_create, (ino_t dir, char *name, mode_t mode,
	uid_t uid, gid_t gid, struct fsdriver_node *node),
	(dir, name, mode, uid, gid, node))
EXCLUSIVE(int, mkdir, fs_mkdir, (ino_t dir, char *name, mode_t mode,
	uid_t uid, gid_t gid), (dir, name, mode, uid, gid))
EXCLUSIVE(int, mknod, fs_mknod, (ino_t dir, char *name, mode_t mode,
	uid_t uid, gid_t gid, dev_t dev), (dir, name, mode, uid, gid, dev))
EXCLUSIVE(int, link, fs_link, (ino_t dir, char *name, ino_t ino),
	(dir, name, ino))
EXCLUSIVE(int, unlink, fs_unlink, (ino_t dir, char *name, int call),
	(dir, name, call))
EXCLUSIVE(int, rename, fs_rename, (ino_t old_dir, char *old_name,
	ino_t new_dir, char *new_name), (old_dir, old_name, new_dir, new_name))
EXCLUSIVE(int, slink, fs_slink, (ino_t dir, char *name, uid_t uid, gid_t gid,
	struct fsdriver_data *data, size_t bytes),
	(dir, name, uid, gid, data, bytes))
EXCLUSIVE(ssize_t, rdlink, fs_rdlink, (ino_t ino, struct fsdriver_data *data,
	size_t bytes), (ino, data, bytes))
EXCLUSIVE(int, chown, fs_chown, (ino_t ino, uid_t uid, gid_t gid,
	mode_t *mode), (ino, uid, gid, mode))
EXCLUSIVE(int, chmod, fs_chmod, (ino_t ino, mode_t *mode), (ino, mode))
EXCLUSIVE(int, utime, fs_utime, (ino_t ino, struct timespec *atime,
	struct timespec *mtime), (ino, atime, mtime))
EXCLUSIVE(int, mountpt, fs_mountpt, (ino_t ino), (ino))
EXCLUSIVE(int, statvfs, fs_statvfs, (struct statvfs *st), (st))
EXCLUSIVE_VOID(sync, fs_sync, (void), ())
EXCLUSIVE_VOID(driver, lmfs_driver, (dev_t dev, char *label), (dev, label))
EXCLUSIVE(ssize_t, bio, lmfs_bio, (dev_t dev, struct fsdriver_data *data,
	size_t bytes, off_t pos, int call), (dev, data, bytes, pos, call))
EXCLUSIVE_VOID(bflush, lmfs_bflush, (dev_t dev), (dev))

struct fsdriver mfs_table = {
	.fdr_mount	= par_mount,
	.fdr_unmount	= par_unmount,
	.fdr_lookup	= par_lookup,
	.fdr_putnode	= par_putnode,
	.fdr_read	= par_read,
	.fdr_write	= par_readwrite,
	.fdr_peek	= par_readwrite,
	.fdr_getdents	= par_getdents,
	.fdr_trunc	= par_trunc,
	.fdr_seek	= par_seek,
	.fdr_create	= par_create,
	.fdr_mkdir	= par_mkdir,
	.fdr_mknod	= par_mknod,
	.fdr_link	= par_link,
	.fdr_unlink	= par_unlink,
	.fdr_rmdir	= par_unlink,
	.fdr_rename	= par_rename,
	.fdr_slink	= par_slink,
	.fdr_rdlink	= par_rdlink,
	.fdr_stat	= par_stat,
	.fdr_chown	= par_chown,
	.fdr_chmod	= par_chmod,
	.fdr_utime	= par_utime,
	.fdr_mountpt	= par_mountpt,
	.fdr_statvfs	= par_statvfs,
	.fdr_sync	= par_sync,
	.fdr_driver	= par_driver,
	.fdr_bread	= par_bio,
	.fdr_bwrite	= par_bio,
	.fdr_bpeek	= par_bio,
	.fdr_poke	= par_readwrite,
	.fdr_bflush	= par_bflush
};
