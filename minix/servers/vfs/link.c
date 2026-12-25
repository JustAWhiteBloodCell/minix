/* This file handles the LINK and UNLINK system calls.  It also deals with
 * deallocating the storage used by a file when the last UNLINK is done to a
 * file and the blocks must be returned to the free block pool.
 *
 * The entry points into this file are
 *   do_link:         perform the LINK system call
 *   do_unlink:	      perform the UNLINK and RMDIR system calls
 *   do_rename:	      perform the RENAME system call
 *   do_truncate:     perform the TRUNCATE system call
 *   do_ftruncate:    perform the FTRUNCATE system call
 *   do_rdlink:       perform the RDLNK system call
 */

#include "fs.h"
#include <sys/stat.h>
#include <fcntl.h>
#include <string.h>
#include <minix/com.h>
#include <minix/callnr.h>
#include <minix/vfsif.h>
#include <sys/dirent.h>
#include <assert.h>
#include "file.h"
#include "path.h"
#include "vnode.h"

/*===========================================================================*
 *				do_link					     *
 *===========================================================================*/
int do_link(void)
{
/* Perform the link(name1, name2) system call. */
  int r = OK;
  struct vnode *vp = NULL, *dirp = NULL;
  struct vmnt *vmp1 = NULL, *vmp2 = NULL;
  char fullpath[PATH_MAX];
  struct lookup resolve;
  vir_bytes vname1, vname2;
  size_t vname1_length, vname2_length;

  vname1 = job_m_in.m_lc_vfs_link.name1;
  vname1_length = job_m_in.m_lc_vfs_link.len1;
  vname2 = job_m_in.m_lc_vfs_link.name2;
  vname2_length = job_m_in.m_lc_vfs_link.len2;

  /* link(2) follows a symbolic link in 'name1'. linkat(2) follows it only
   * with AT_SYMLINK_FOLLOW. */
  lookup_init(&resolve, fullpath, PATH_NOFLAGS, &vmp1, &vp);
  if (self->w_at_call && !(self->w_at_flags & AT_SYMLINK_FOLLOW))
	resolve.l_flags |= PATH_RET_SYMLINK;
  resolve.l_vmnt_lock = VMNT_WRITE;
  resolve.l_vnode_lock = VNODE_READ;

  /* See if 'name1' (file to be linked to) exists. */
  if (fetch_name(vname1, vname1_length, fullpath) != OK) return(err_code);
  if ((vp = eat_path(&resolve, fp)) == NULL) return(err_code);

  /* Does the final directory of 'name2' exist? */
  lookup_init(&resolve, fullpath, PATH_NOFLAGS, &vmp2, &dirp);
  resolve.l_start = self->w_at_dir[1];
  resolve.l_vmnt_lock = VMNT_READ;
  resolve.l_vnode_lock = VNODE_WRITE;
  if (fetch_name(vname2, vname2_length, fullpath) != OK)
	r = err_code;
  else if ((dirp = last_dir(&resolve, fp)) == NULL)
	r = err_code;

  if (r != OK) {
	unlock_vnode(vp);
	unlock_vmnt(vmp1);
	put_vnode(vp);
	return(r);
  }

  /* Check for links across devices. */
  if (vp->v_vmnt != dirp->v_vmnt)
	r = EXDEV;
  else
	r = forbidden(fp, dirp, W_BIT | X_BIT);

  if (r == OK)
	r = req_link(vp->v_fs_e, dirp->v_inode_nr, fullpath,
		     vp->v_inode_nr);
  if (r == OK) {
	kqueue_vnode(vp, NOTE_LINK);
	kqueue_vnode(dirp, NOTE_WRITE);
	inotify_vnode(vp, IN_ATTRIB);
	inotify_entry(dirp, fullpath, IN_CREATE, 0, 0);
  }

  unlock_vnode(vp);
  unlock_vnode(dirp);
  if (vmp2 != NULL) unlock_vmnt(vmp2);
  unlock_vmnt(vmp1);
  put_vnode(vp);
  put_vnode(dirp);
  return(r);
}

/*===========================================================================*
 *				watched_entry				     *
 *===========================================================================*/
static struct vnode *watched_entry(struct vnode *dirp, const char *name)
{
/* If a kqueue watches files, give the vnode of entry 'name' of directory
 * 'dirp' with a reference and without a lock, else NULL. The caller locks
 * 'dirp'. The caller gives the vnode to kqueue_vnode() after the change,
 * and then calls put_vnode().
 */
  char path[PATH_MAX];
  struct lookup lookup;
  struct vnode *vp;
  struct vmnt *vmp;

  if (!vnode_events_wanted()) return(NULL);

  strlcpy(path, name, sizeof(path));
  lookup_init(&lookup, path, PATH_RET_SYMLINK, &vmp, &vp);
  lookup.l_vmnt_lock = VMNT_READ;
  lookup.l_vnode_lock = VNODE_READ;
  if ((vp = advance(dirp, &lookup, fp)) == NULL)
	return(NULL);
  unlock_vnode(vp);
  if (vmp != NULL) unlock_vmnt(vmp);
  return(vp);
}

/*===========================================================================*
 *				do_unlink				     *
 *===========================================================================*/
int do_unlink(void)
{
/* Perform the unlink(name) or rmdir(name) system call. The code for these two
 * is almost the same.  They differ only in some condition testing.  Unlink()
 * may be used by the superuser to do dangerous things; rmdir() may not.
 * The syscall might provide 'name' embedded in the message.
 */
  struct vnode *dirp, *dirp_l, *vp;
  struct vmnt *vmp, *vmp2;
  int r;
  char fullpath[PATH_MAX];
  struct lookup resolve, stickycheck;

  if (copy_path(fullpath, sizeof(fullpath)) != OK)
	return(err_code);

  lookup_init(&resolve, fullpath, PATH_RET_SYMLINK, &vmp, &dirp_l);
  resolve.l_vmnt_lock = VMNT_WRITE;
  resolve.l_vnode_lock = VNODE_WRITE;

  /* Get the last directory in the path. */
  if ((dirp = last_dir(&resolve, fp)) == NULL) return(err_code);

  /* Make sure that the object is a directory */
  if (!S_ISDIR(dirp->v_mode)) {
	unlock_vnode(dirp);
	unlock_vmnt(vmp);
	put_vnode(dirp);
	return(ENOTDIR);
  }

  /* The caller must have both search and execute permission */
  if ((r = forbidden(fp, dirp, X_BIT | W_BIT)) != OK) {
	unlock_vnode(dirp);
	unlock_vmnt(vmp);
	put_vnode(dirp);
	return(r);
  }

  /* Also, if the sticky bit is set, only the owner of the file or a privileged
     user is allowed to unlink */
  if ((dirp->v_mode & S_ISVTX) == S_ISVTX) {
	/* Look up inode of file to unlink to retrieve owner */
	lookup_init(&stickycheck, resolve.l_path, PATH_RET_SYMLINK, &vmp2, &vp);
	stickycheck.l_vmnt_lock = VMNT_READ;
	stickycheck.l_vnode_lock = VNODE_READ;
	vp = advance(dirp, &stickycheck, fp);
	assert(vmp2 == NULL);
	if (vp != NULL) {
		if (vp->v_uid != fp->fp_effuid && fp->fp_effuid != SU_UID)
			r = EPERM;
		unlock_vnode(vp);
		put_vnode(vp);
	} else
		r = err_code;
	if (r != OK) {
		unlock_vnode(dirp);
		unlock_vmnt(vmp);
		put_vnode(dirp);
		return(r);
	}
  }

  vp = watched_entry(dirp, fullpath);

  upgrade_vmnt_lock(vmp);

  if (job_call_nr == VFS_UNLINK)
	  r = req_unlink(dirp->v_fs_e, dirp->v_inode_nr, fullpath);
  else
	  r = req_rmdir(dirp->v_fs_e, dirp->v_inode_nr, fullpath);
  if (r == OK) {
	kqueue_vnode(vp, NOTE_DELETE);
	kqueue_vnode(dirp, NOTE_WRITE |
	    (job_call_nr == VFS_RMDIR ? NOTE_LINK : 0));
	inotify_entry(dirp, fullpath, IN_DELETE,
	    job_call_nr == VFS_RMDIR ? IN_ISDIR : 0, 0);
	inotify_unlinked(vp);
  }
  if (vp != NULL) put_vnode(vp);
  unlock_vnode(dirp);
  unlock_vmnt(vmp);
  put_vnode(dirp);
  return(r);
}

/*===========================================================================*
 *				rename_events				     *
 *===========================================================================*/
static void rename_events(struct vnode *old_dirp, const char *old_name,
	struct vnode *new_dirp, const char *new_name, struct vnode *old_vp,
	struct vnode *new_vp)
{
/* Give the inotify events of a rename: the two entries have the same
 * cookie. 'old_vp' is the file, and 'new_vp' the file that the rename
 * replaced; watched_entry() gave them.
 */
  uint32_t cookie, flags;

  if (!inotify_wanted()) return;

  cookie = inotify_cookie();
  flags = (old_vp != NULL && S_ISDIR(old_vp->v_mode)) ? IN_ISDIR : 0;
  inotify_entry(old_dirp, old_name, IN_MOVED_FROM, flags, cookie);
  inotify_entry(new_dirp, new_name, IN_MOVED_TO, flags, cookie);
  inotify_vnode(old_vp, IN_MOVE_SELF);
  inotify_unlinked(new_vp);
}

/*===========================================================================*
 *				do_rename				     *
 *===========================================================================*/
int do_rename(void)
{
/* Perform the rename(name1, name2) system call. */
  int r = OK, r1;
  struct vnode *old_dirp = NULL, *new_dirp = NULL, *new_dirp_l = NULL, *vp;
  struct vnode *old_vp = NULL, *new_vp = NULL;
  struct vmnt *oldvmp, *newvmp, *vmp2;
  char old_name[PATH_MAX];
  char fullpath[PATH_MAX];
  struct lookup resolve, stickycheck;
  vir_bytes vname1, vname2;
  size_t vname1_length, vname2_length;

  vname1 = job_m_in.m_lc_vfs_link.name1;
  vname1_length = job_m_in.m_lc_vfs_link.len1;
  vname2 = job_m_in.m_lc_vfs_link.name2;
  vname2_length = job_m_in.m_lc_vfs_link.len2;

  lookup_init(&resolve, fullpath, PATH_RET_SYMLINK, &oldvmp, &old_dirp);
  /* Do not yet request exclusive lock on vmnt to prevent deadlocks later on */
  resolve.l_vmnt_lock = VMNT_WRITE;
  resolve.l_vnode_lock = VNODE_WRITE;

  /* See if 'name1' (existing file) exists.  Get dir and file inodes. */
  if (fetch_name(vname1, vname1_length, fullpath) != OK) return(err_code);
  if ((old_dirp = last_dir(&resolve, fp)) == NULL) return(err_code);

  /* If the sticky bit is set, only the owner of the file or a privileged
     user is allowed to rename */
  if ((old_dirp->v_mode & S_ISVTX) == S_ISVTX) {
	/* Look up inode of file to unlink to retrieve owner */
	lookup_init(&stickycheck, resolve.l_path, PATH_RET_SYMLINK, &vmp2, &vp);
	stickycheck.l_vmnt_lock = VMNT_READ;
	stickycheck.l_vnode_lock = VNODE_READ;
	vp = advance(old_dirp, &stickycheck, fp);
	assert(vmp2 == NULL);
	if (vp != NULL) {
		if(vp->v_uid != fp->fp_effuid && fp->fp_effuid != SU_UID)
			r = EPERM;
		unlock_vnode(vp);
		put_vnode(vp);
	} else
		r = err_code;
	if (r != OK) {
		unlock_vnode(old_dirp);
		unlock_vmnt(oldvmp);
		put_vnode(old_dirp);
		return(r);
	}
  }

  /* Save the last component of the old name */
  if (strlen(fullpath) >= sizeof(old_name)) {
	unlock_vnode(old_dirp);
	unlock_vmnt(oldvmp);
	put_vnode(old_dirp);
	return(ENAMETOOLONG);
  }
  strlcpy(old_name, fullpath, PATH_MAX);

  /* See if 'name2' (new name) exists.  Get dir inode */
  lookup_init(&resolve, fullpath, PATH_RET_SYMLINK, &newvmp, &new_dirp_l);
  resolve.l_start = self->w_at_dir[1];
  resolve.l_vmnt_lock = VMNT_READ;
  resolve.l_vnode_lock = VNODE_WRITE;
  if (fetch_name(vname2, vname2_length, fullpath) != OK) r = err_code;
  else if ((new_dirp = last_dir(&resolve, fp)) == NULL) r = err_code;

  /* We used a separate vnode pointer to see whether we obtained a lock on the
   * new_dirp vnode. If the new directory and old directory are the same, then
   * the VNODE_WRITE lock on new_dirp will fail. In that case, new_dirp_l will
   * be NULL, but new_dirp will not.
   */
  if (new_dirp == old_dirp) assert(new_dirp_l == NULL);

  if (r != OK) {
	unlock_vnode(old_dirp);
	unlock_vmnt(oldvmp);
	put_vnode(old_dirp);
	return(r);
  }

  /* Both parent directories must be on the same device. */
  if (old_dirp->v_vmnt != new_dirp->v_vmnt) r = EXDEV;

  /* Parent dirs must be writable, searchable and on a writable device */
  if ((r1 = forbidden(fp, old_dirp, W_BIT|X_BIT)) != OK ||
      (r1 = forbidden(fp, new_dirp, W_BIT|X_BIT)) != OK) r = r1;

  if (r == OK) {
	old_vp = watched_entry(old_dirp, old_name);
	new_vp = watched_entry(new_dirp, fullpath);
	upgrade_vmnt_lock(oldvmp); /* Upgrade to exclusive access */
	r = req_rename(old_dirp->v_fs_e, old_dirp->v_inode_nr, old_name,
		       new_dirp->v_inode_nr, fullpath);
	if (r == OK && old_vp != new_vp) {
		kqueue_vnode(old_vp, NOTE_RENAME);
		kqueue_vnode(new_vp, NOTE_DELETE);
		kqueue_vnode(old_dirp, NOTE_WRITE);
		if (new_dirp != old_dirp)
			kqueue_vnode(new_dirp, NOTE_WRITE);
		rename_events(old_dirp, old_name, new_dirp, fullpath,
		    old_vp, new_vp);
	}
	if (old_vp != NULL) put_vnode(old_vp);
	if (new_vp != NULL) put_vnode(new_vp);
  }

  unlock_vnode(old_dirp);
  unlock_vmnt(oldvmp);
  if (new_dirp_l) unlock_vnode(new_dirp_l);
  if (newvmp) unlock_vmnt(newvmp);

  put_vnode(old_dirp);
  put_vnode(new_dirp);

  return(r);
}

/*===========================================================================*
 *				do_truncate				     *
 *===========================================================================*/
int do_truncate(void)
{
/* truncate_vnode() does the actual work of do_truncate() and do_ftruncate().
 * do_truncate() and do_ftruncate() have to get hold of the inode, either
 * by name or fd, do checks on it, and call truncate_inode() to do the
 * work.
 */
  struct vnode *vp;
  struct vmnt *vmp;
  int r;
  char fullpath[PATH_MAX];
  struct lookup resolve;
  off_t length;
  vir_bytes vname;
  size_t vname_length;

  vname = job_m_in.m_lc_vfs_truncate.name;
  vname_length = job_m_in.m_lc_vfs_truncate.len;

  lookup_init(&resolve, fullpath, PATH_NOFLAGS, &vmp, &vp);
  resolve.l_vmnt_lock = VMNT_READ;
  resolve.l_vnode_lock = VNODE_WRITE;

  length = job_m_in.m_lc_vfs_truncate.offset;
  if (length < 0) return(EINVAL);

  /* Temporarily open file */
  if (fetch_name(vname, vname_length, fullpath) != OK) return(err_code);
  if ((vp = eat_path(&resolve, fp)) == NULL) return(err_code);

  /* Ask FS to truncate the file */
  if ((r = forbidden(fp, vp, W_BIT)) == OK) {
	/* If the file size does not change, do not make the actual call. This
	 * ensures that the file times are retained when the file size remains
	 * the same, which is a POSIX requirement.
	 */
	if (S_ISREG(vp->v_mode) && vp->v_size == length)
		r = OK;
	else
		r = truncate_vnode(vp, length);
  }

  unlock_vnode(vp);
  unlock_vmnt(vmp);
  put_vnode(vp);
  return(r);
}

/*===========================================================================*
 *				do_ftruncate				     *
 *===========================================================================*/
int do_ftruncate(void)
{
/* As with do_truncate(), truncate_vnode() does the actual work. */
  struct filp *rfilp;
  struct vnode *vp;
  int r, fd;
  off_t length;

  fd = job_m_in.m_lc_vfs_truncate.fd;

  length = job_m_in.m_lc_vfs_truncate.offset;
  if (length < 0) return(EINVAL);

  /* File is already opened; get a vnode pointer from filp */
  if ((rfilp = get_filp(fd, VNODE_WRITE)) == NULL)
	return(err_code);

  vp = rfilp->filp_vno;

  if (!(rfilp->filp_mode & W_BIT))
	r = EBADF;
  else if (S_ISREG(vp->v_mode) && vp->v_size == length)
	/* If the file size does not change, do not make the actual call. This
	 * ensures that the file times are retained when the file size remains
	 * the same, which is a POSIX requirement.
	 */
	r = OK;
  else
	r = truncate_vnode(vp, length);

  unlock_filp(rfilp);
  return(r);
}


/*===========================================================================*
 *				truncate_vnode				     *
 *===========================================================================*/
int
truncate_vnode(struct vnode *vp, off_t newsize)
{
/* Truncate a regular file or a pipe */
  int r;

  assert(tll_locked_by_me(&vp->v_lock));
  if (!S_ISREG(vp->v_mode) && !S_ISFIFO(vp->v_mode)) return(EINVAL);

  if ((r = seal_check_size(vp, newsize)) != OK)
	return(r);

  /* We must not compare the old and the new size here: this function may be
   * called for open(2), which requires an update to the file times if O_TRUNC
   * is given, even if the file size remains the same.
   */
  if ((r = req_ftrunc(vp->v_fs_e, vp->v_inode_nr, newsize, 0)) == OK) {
	kqueue_vnode(vp, NOTE_ATTRIB |
	    (newsize > vp->v_size ? NOTE_EXTEND : NOTE_WRITE));
	inotify_vnode(vp, IN_MODIFY);
	vp->v_size = newsize;
  }
  return(r);
}


/*===========================================================================*
 *				seal_check_size				     *
 *===========================================================================*/
int
seal_check_size(const struct vnode *vp, off_t newsize)
{
/* A memfd file with F_SEAL_SHRINK cannot become smaller, and one with
 * F_SEAL_GROW cannot become larger (fcntl(2), F_ADD_SEALS).
 */

  if ((vp->v_seals & F_SEAL_SHRINK) && newsize < vp->v_size)
	return(EPERM);
  if ((vp->v_seals & F_SEAL_GROW) && newsize > vp->v_size)
	return(EPERM);
  return(OK);
}


/*===========================================================================*
 *                             do_slink					     *
 *===========================================================================*/
int do_slink(void)
{
/* Perform the symlink(name1, name2) system call. */
  int r;
  struct vnode *vp;
  struct vmnt *vmp;
  char fullpath[PATH_MAX];
  struct lookup resolve;
  vir_bytes vname1, vname2;
  size_t vname1_length, vname2_length;

  lookup_init(&resolve, fullpath, PATH_NOFLAGS, &vmp, &vp);
  resolve.l_vmnt_lock = VMNT_WRITE;
  resolve.l_vnode_lock = VNODE_WRITE;

  vname1 = job_m_in.m_lc_vfs_link.name1;
  vname1_length = job_m_in.m_lc_vfs_link.len1;
  vname2 = job_m_in.m_lc_vfs_link.name2;
  vname2_length = job_m_in.m_lc_vfs_link.len2;

  if (vname1_length <= 1) return(ENOENT);
  if (vname1_length >= _POSIX_SYMLINK_MAX) return(ENAMETOOLONG);

  /* Get dir inode of 'name2' */
  if (fetch_name(vname2, vname2_length, fullpath) != OK) return(err_code);
  if ((vp = last_dir(&resolve, fp)) == NULL) return(err_code);
  if ((r = forbidden(fp, vp, W_BIT|X_BIT)) == OK) {
	r = req_slink(vp->v_fs_e, vp->v_inode_nr, fullpath, who_e,
		      vname1, vname1_length - 1, fp->fp_effuid,
		      fp->fp_effgid);
	if (r == OK) {
		kqueue_vnode(vp, NOTE_WRITE);
		inotify_entry(vp, fullpath, IN_CREATE, 0, 0);
	}
  }

  unlock_vnode(vp);
  unlock_vmnt(vmp);
  put_vnode(vp);

  return(r);
}

/*===========================================================================*
 *                              rdlink_direct                                *
 *===========================================================================*/
int
rdlink_direct(
	char *orig_path,
	char link_path[PATH_MAX], /* should have length PATH_MAX */
	struct fproc *rfp
)
{
/* Perform a readlink()-like call from within the VFS */
  int r;
  struct vnode *vp;
  struct vmnt *vmp;
  struct lookup resolve;

  lookup_init(&resolve, link_path, PATH_RET_SYMLINK, &vmp, &vp);
  resolve.l_vmnt_lock = VMNT_READ;
  resolve.l_vnode_lock = VNODE_READ;

  /* Temporarily open the file containing the symbolic link. Use link_path
   * for temporary storage to keep orig_path untouched. */
  strncpy(link_path, orig_path, PATH_MAX);	/* PATH_MAX includes '\0' */
  link_path[PATH_MAX - 1] = '\0';
  if ((vp = eat_path(&resolve, rfp)) == NULL) return(err_code);

  /* Make sure this is a symbolic link */
  if (!S_ISLNK(vp->v_mode))
	r = EINVAL;
  else
	r = req_rdlink(vp->v_fs_e, vp->v_inode_nr, NONE, (vir_bytes) link_path,
		       PATH_MAX - 1, 1);

  if (r > 0) link_path[r] = '\0';	/* Terminate string when succesful */

  unlock_vnode(vp);
  unlock_vmnt(vmp);
  put_vnode(vp);

  return r;
}

/*===========================================================================*
 *                             do_rdlink				     *
 *===========================================================================*/
int do_rdlink(void)
{
/* Perform the readlink(name, buf, bufsize) system call. */
  int r;
  struct vnode *vp;
  struct vmnt *vmp;
  char fullpath[PATH_MAX];
  struct lookup resolve;
  vir_bytes vname;
  size_t vname_length, buf_size;
  vir_bytes buf;

  vname = job_m_in.m_lc_vfs_readlink.name;
  vname_length = job_m_in.m_lc_vfs_readlink.namelen;
  buf = job_m_in.m_lc_vfs_readlink.buf;
  buf_size = job_m_in.m_lc_vfs_readlink.bufsize;
  if (buf_size > SSIZE_MAX) return(EINVAL);

  lookup_init(&resolve, fullpath, PATH_RET_SYMLINK, &vmp, &vp);
  resolve.l_vmnt_lock = VMNT_READ;
  resolve.l_vnode_lock = VNODE_READ;

  /* Temporarily open the file containing the symbolic link */
  if (fetch_name(vname, vname_length, fullpath) != OK) return(err_code);
  if ((vp = eat_path(&resolve, fp)) == NULL) return(err_code);

  /* Make sure this is a symbolic link */
  if (!S_ISLNK(vp->v_mode))
	r = EINVAL;
  else
	r = req_rdlink(vp->v_fs_e, vp->v_inode_nr, who_e, buf, buf_size, 0);

  unlock_vnode(vp);
  unlock_vmnt(vmp);
  put_vnode(vp);

  return(r);
}
