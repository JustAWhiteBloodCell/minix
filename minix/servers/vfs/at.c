/* This file contains the VFS_AT call, for openat(2) and the other *at calls.
 *
 * A VFS_AT request holds a path call (VFS_OPEN, VFS_STAT, ...) and one or
 * two directory file descriptors. VFS does the path call as usual, but a
 * relative path starts in the directory of the descriptor and not in the
 * working directory. Thus each path call of VFS gets its *at form, and the
 * request messages of the path calls do not change.
 *
 * The entry points into this file are
 *   do_at:	perform the VFS_AT system call
 */

#include "fs.h"
#include <fcntl.h>
#include <minix/callnr.h>
#include <sys/stat.h>
#include "file.h"
#include "vnode.h"

/*===========================================================================*
 *				at_flags				     *
 *===========================================================================*/
static int
at_flags(int call)
{
/* Give the AT_ flags that VFS_AT accepts for a path call, or -1 if VFS_AT
 * does not accept the call.
 */
  switch (call) {
  case VFS_ACCESS:
	return(AT_EACCESS);
  case VFS_LINK:
	return(AT_SYMLINK_FOLLOW);
  case VFS_OPEN:
  case VFS_CREAT:
  case VFS_STAT:
  case VFS_LSTAT:
  case VFS_MKDIR:
  case VFS_MKNOD:
  case VFS_UNLINK:
  case VFS_RMDIR:
  case VFS_READLINK:
  case VFS_CHMOD:
  case VFS_CHOWN:
  case VFS_UTIMENS:
  case VFS_SYMLINK:
  case VFS_RENAME:
  case VFS_INOTIFY:
	return(0);
  default:
	return(-1);
  }
}

/*===========================================================================*
 *				get_at_dir				     *
 *===========================================================================*/
static int
get_at_dir(int dirfd, struct vnode **vpp)
{
/* Get the directory of 'dirfd' with a reference, or NULL for AT_FDCWD. */
  struct filp *f;
  struct vnode *vp;

  *vpp = NULL;
  if (dirfd == AT_FDCWD)
	return(OK);

  /* The file descriptor table is locked during the call, thus the filp
   * stays open.
   */
  if ((f = get_filp(dirfd, VNODE_NONE)) == NULL)
	return(err_code);

  vp = f->filp_vno;
  if (!S_ISDIR(vp->v_mode))
	return(ENOTDIR);

  dup_vnode(vp);
  *vpp = vp;
  return(OK);
}

/*===========================================================================*
 *				do_at					     *
 *===========================================================================*/
int
do_at(void)
{
/* Perform the VFS_AT system call: do a path call with the start directories
 * of its relative paths.
 */
  message m;
  struct vnode *dirs[2] = { NULL, NULL };
  int call, flags, allowed, i, r;

  call = job_m_in.m_lc_vfs_at.call;
  flags = job_m_in.m_lc_vfs_at.flags;

  if ((allowed = at_flags(call)) < 0)
	return(EINVAL);
  if ((flags & ~allowed) != 0)
	return(EINVAL);

  r = sys_datacopy_wrapper(who_e, job_m_in.m_lc_vfs_at.msg, SELF,
	(vir_bytes) &m, sizeof(m));
  if (r != OK)
	return(r);

  if ((r = get_at_dir(job_m_in.m_lc_vfs_at.dirfd1, &dirs[0])) != OK ||
      (r = get_at_dir(job_m_in.m_lc_vfs_at.dirfd2, &dirs[1])) != OK)
	goto out;

  /* The path call reads its request from job_m_in, and lookup_init() gives
   * each lookup the first start directory. The second path of VFS_LINK and
   * VFS_RENAME uses the second start directory.
   */
  m.m_source = who_e;
  m.m_type = call;
  job_m_in = m;

  self->w_at_call = TRUE;
  self->w_at_dir[0] = dirs[0];
  self->w_at_dir[1] = dirs[1];
  self->w_at_flags = flags;

  r = (*call_vec[call - VFS_BASE])();

  self->w_at_call = FALSE;
  self->w_at_dir[0] = NULL;
  self->w_at_dir[1] = NULL;
  self->w_at_flags = 0;

out:
  for (i = 0; i < 2; i++)
	if (dirs[i] != NULL)
		put_vnode(dirs[i]);

  return(r);
}
