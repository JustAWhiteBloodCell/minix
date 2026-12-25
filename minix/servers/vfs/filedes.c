/* This file contains the procedures that manipulate file descriptors.
 *
 * The entry points into this file are
 *   get_fd:	    look for free file descriptor and free filp slots
 *   get_filp:	    look up the filp entry for a given file descriptor
 *   find_filp:	    find a filp slot that points to a given vnode
 *   inval_filp:    invalidate a filp and associated fd's, only let close()
 *                  happen on it
 *   do_copyfd:     copies a file descriptor from or to another endpoint
 */

#include <sys/select.h>
#include <minix/callnr.h>
#include <minix/u64.h>
#include <assert.h>
#include <sys/stat.h>
#include "fs.h"
#include "file.h"
#include "vnode.h"


#if LOCK_DEBUG
/*===========================================================================*
 *				check_filp_locks			     *
 *===========================================================================*/
void check_filp_locks_by_me(void)
{
/* Check whether this thread still has filp locks held */
  struct filp *f;
  int r;

  for (f = &filp[0]; f < &filp[filp_top]; f++) {
	r = mutex_trylock(&f->filp_lock);
	if (r == -EDEADLK)
		panic("Thread %d still holds filp lock on filp %p call_nr=%d\n",
		      thread_id(), f, job_call_nr);
	else if (r == 0) {
		/* We just obtained the lock, release it */
		mutex_unlock(&f->filp_lock);
	}
  }
}
#endif

/*===========================================================================*
 *				check_filp_locks			     *
 *===========================================================================*/
void check_filp_locks(void)
{
  struct filp *f;
  int r, count = 0;

  for (f = &filp[0]; f < &filp[filp_top]; f++) {
	r = mutex_trylock(&f->filp_lock);
	if (r == -EBUSY) {
		/* Mutex is still locked */
		count++;
	} else if (r == 0) {
		/* We just obtained a lock, don't want it */
		mutex_unlock(&f->filp_lock);
	} else
		panic("filp_lock weird state");
  }
  if (count) panic("locked filps");
#if 0
  else printf("check_filp_locks OK\n");
#endif
}

/*===========================================================================*
 *				init_filps				     *
 *===========================================================================*/
void init_filps(void)
{
/* Initialize filps */
  struct filp *f;

  nr_filps = env_table_size(FILPS_PARAM, FILPS_DEFAULT, FILPS_MIN, FILPS_MAX,
	TRUE);
  if ((filp = calloc(nr_filps, sizeof(filp[0]))) == NULL)
	panic("no memory for %d filps", nr_filps);
  filp_top = 0;

  for (f = &filp[0]; f < &filp[nr_filps]; f++) {
	if (mutex_init(&f->filp_lock, NULL) != 0)
		panic("Failed to initialize filp mutex");
  }

}

/*===========================================================================*
 *				check_fds				     *
 *===========================================================================*/
int check_fds(struct fproc *rfp, int nfds)
{
/* Check whether at least 'nfds' file descriptors can be created in the process
 * 'rfp'.  Return OK on success, or otherwise an appropriate error code.
 */
  struct fdtable *fdt = rfp->fp_fdt;
  int i;

  assert(nfds >= 1);

  for (i = 0; i < fdt->fd_nofile_cur; i++) {
	if (fdt_filp(fdt, i) == NULL) {
		if (--nfds == 0)
			return OK;
	}
  }

  return EMFILE;
}

/* Chunk 0 of the table of each process slot. */
static struct fdchunk fd_chunk0[NR_PROCS];

/*===========================================================================*
 *				fdt_init				     *
 *===========================================================================*/
void fdt_init(struct fdtable *fdt, int slot)
{
/* Give the table of process slot 'slot' its first chunk, with all
 * descriptors free, and the limits of the boot parameters.
 */
  static int nofile_cur = -1, nofile_max;

  if (nofile_cur < 0) {
	nofile_max = env_table_size(NOFILE_MAX_PARAM, NOFILE_MAX_DEFAULT,
		FD_CHUNK, FD_TABLE_MAX, TRUE);
	nofile_cur = env_table_size(NOFILE_PARAM, NOFILE_DEFAULT, 64,
		nofile_max, TRUE);
  }

  memset(fdt->fd_chunk, 0, sizeof(fdt->fd_chunk));
  memset(&fd_chunk0[slot], 0, sizeof(fd_chunk0[slot]));
  fdt->fd_chunk[0] = &fd_chunk0[slot];
  fdt->fd_nkqueues = 0;
  if (slot == _ENDPOINT_P(VM_PROC_NR)) {
	fdt->fd_nofile_cur = FD_TABLE_MAX;
	fdt->fd_nofile_max = FD_TABLE_MAX;
  } else {
	fdt->fd_nofile_cur = nofile_cur;
	fdt->fd_nofile_max = nofile_max;
  }
}

/*===========================================================================*
 *				fdt_alloc				     *
 *===========================================================================*/
int fdt_alloc(struct fdtable *fdt, int fd)
{
/* Allocate the chunk of descriptor 'fd' of table 'fdt', if it is not
 * allocated. The new chunk has all descriptors free. A thread that reads the
 * table without its lock sees NULL or the full chunk.
 */
  struct fdchunk *c;

  assert(fd >= 0 && fd < FD_TABLE_MAX);
  if (FDT_CHUNK(fdt, fd) != NULL)
	return(OK);
  /* malloc() is not for threads in shared mode. Another call of the process
   * cannot change the table meanwhile: the caller has the lock of the table.
   */
  (void) thread_exclusive();
  if ((c = calloc(1, sizeof(*c))) == NULL)
	return(ENOMEM);
  __sync_synchronize();
  FDT_CHUNK(fdt, fd) = c;
  return(OK);
}

/*===========================================================================*
 *				fdt_copy				     *
 *===========================================================================*/
int fdt_copy(struct fdtable *dst, struct fdtable *src)
{
/* Give table 'dst' (of a new process) the descriptors and the FD_CLOEXEC
 * flags of table 'src', and free the other chunks of 'dst'. The table of
 * the new process is not in use.
 */
  int i;

  for (i = 0; i < FD_CHUNKS; i++) {
	if (src->fd_chunk[i] != NULL) {
		if (fdt_alloc(dst, i * FD_CHUNK) != OK)
			return(ENOMEM);
		*dst->fd_chunk[i] = *src->fd_chunk[i];
	} else if (dst->fd_chunk[i] != NULL) {
		if (i == 0)
			memset(dst->fd_chunk[0], 0, sizeof(*dst->fd_chunk[0]));
		else {
			free(dst->fd_chunk[i]);
			dst->fd_chunk[i] = NULL;
		}
	}
  }
  dst->fd_nofile_cur = src->fd_nofile_cur;
  dst->fd_nofile_max = src->fd_nofile_max;
  dst->fd_nkqueues = 0;		/* a child does not get the kqueues */
  return(OK);
}

/*===========================================================================*
 *				fdt_max					     *
 *===========================================================================*/
int fdt_max(struct fdtable *fdt)
{
/* Give the highest open descriptor of table 'fdt', or -1 if there is none. */
  struct fdchunk *c;
  int i, fd;

  for (i = FD_CHUNKS - 1; i >= 0; i--) {
	if ((c = fdt->fd_chunk[i]) == NULL)
		continue;
	for (fd = FD_CHUNK - 1; fd >= 0; fd--)
		if (c->fc_filp[fd] != NULL)
			return(i * FD_CHUNK + fd);
  }
  return(-1);
}

/*===========================================================================*
 *				fdt_next				     *
 *===========================================================================*/
int fdt_next(struct fdtable *fdt, int fd)
{
/* Give the first open descriptor of table 'fdt' at or above 'fd', or -1 if
 * there is none. A loop over the open descriptors skips the chunks that are
 * not allocated.
 */
  struct fdchunk *c;

  for (; fd >= 0 && fd < FD_TABLE_MAX; fd++) {
	if ((c = FDT_CHUNK(fdt, fd)) == NULL) {
		fd = (fd / FD_CHUNK + 1) * FD_CHUNK - 1;
		continue;
	}
	if (c->fc_filp[fd % FD_CHUNK] != NULL)
		return(fd);
  }
  return(-1);
}

/*===========================================================================*
 *				get_fd					     *
 *===========================================================================*/
int get_fd(struct fproc *rfp, int start, mode_t bits, int *k, struct filp **fpt)
{
/* Look for a free file descriptor and a free filp slot.  Fill in the mode word
 * in the latter, but don't claim either one yet, since the open() or creat()
 * may yet fail.
 */

  register int i, limit = rfp->fp_fdt->fd_nofile_cur;

  /* Search the file descriptor table for a free file descriptor below the
   * limit of the process (RLIMIT_NOFILE).
   */
  for (i = start; i < limit; i++) {
	if (fdt_filp(rfp->fp_fdt, i) == NULL) {
		/* A file descriptor has been located. */
		*k = i;
		break;
	}
  }

  /* Check to see if a file descriptor has been found. */
  if (i >= limit) return(EMFILE);
  if (fdt_alloc(rfp->fp_fdt, i) != OK) return(ENOMEM);

  /* If we don't care about a filp, return now */
  if (fpt == NULL) return(OK);

  return get_free_filp(bits, fpt);
}

/*===========================================================================*
 *				get_free_filp				     *
 *===========================================================================*/
int get_free_filp(mode_t bits, struct filp **fpt)
{
/* Find a free filp slot, lock it and fill in the mode word, but do not claim
 * it: the caller sets filp_count.
 */
  struct filp *f;
  int top, old_top;

  for (f = &filp[0]; f < &filp[nr_filps]; f++) {
	assert(f->filp_count >= 0);
	if (f->filp_count == 0 && mutex_trylock(&f->filp_lock) == 0) {
		/* Another open can have used the filp before the lock. */
		if (f->filp_count != 0) {
			(void) mutex_unlock(&f->filp_lock);
			continue;
		}
		f->filp_mode = bits;
		f->filp_pos = 0;
		f->filp_selectors = 0;
		f->filp_select_ops = 0;
		f->filp_pipe_select_ops = 0;
		f->filp_select_dev = NO_DEV;
		f->filp_kqueue = NULL;
		f->filp_inotify = NULL;
		f->filp_in_parent = NULL;
		f->filp_flags = 0;
		f->filp_select_flags = 0;
		f->filp_softlock = NULL;
		f->filp_ioctl_fp = NULL;
		top = (int) (f - filp) + 1;
		while ((old_top = filp_top) < top &&
		    !__sync_bool_compare_and_swap(&filp_top, old_top, top))
			;
		*fpt = f;
		return(OK);
	}
  }

  /* If control passes here, the filp table must be full.  Report that back. */
  return(ENFILE);
}


/*===========================================================================*
 *				get_filp				     *
 *===========================================================================*/
struct filp *
get_filp(
	int fild,			/* file descriptor */
	tll_access_t locktype
)
{
/* See if 'fild' refers to a valid file descr.  If so, return its filp ptr. */

  return get_filp2(fp, fild, locktype);
}


/*===========================================================================*
 *				get_filp2				     *
 *===========================================================================*/
struct filp *
get_filp2(
	register struct fproc *rfp,
	int fild,			/* file descriptor */
	tll_access_t locktype
)
{
/* See if 'fild' refers to a valid file descr.  If so, return its filp ptr. */
  struct filp *filp;

  filp = NULL;
  if (fild < 0 || fild >= FD_TABLE_MAX)
	err_code = EBADF;
  else if (locktype != VNODE_OPCL && fdt_filp(rfp->fp_fdt, fild) != NULL &&
		fdt_filp(rfp->fp_fdt, fild)->filp_mode == FILP_CLOSED)
	err_code = EIO; /* disallow all use except close(2) */
  else if ((filp = fdt_filp(rfp->fp_fdt, fild)) == NULL)
	err_code = EBADF;
  else if (locktype != VNODE_NONE)	/* Only lock the filp if requested */
	lock_filp(filp, locktype);	/* All is fine */

  return(filp);	/* may also be NULL */
}


/*===========================================================================*
 *				find_filp				     *
 *===========================================================================*/
struct filp *find_filp(struct vnode *vp, mode_t bits)
{
/* Find a filp slot that refers to the vnode 'vp' in a way as described
 * by the mode bit 'bits'. Used for determining whether somebody is still
 * interested in either end of a pipe.  Also used when opening a FIFO to
 * find partners to share a filp field with (to shared the file position).
 * Like 'get_fd' it performs its job by linear search through the filp table.
 */

  struct filp *f;

  for (f = &filp[0]; f < &filp[filp_top]; f++) {
	if (f->filp_count != 0 && f->filp_vno == vp && (f->filp_mode & bits)) {
		return(f);
	}
  }

  /* If control passes here, the filp wasn't there.  Report that back. */
  return(NULL);
}

/*===========================================================================*
 *				find_filp_by_sock_dev			     *
 *===========================================================================*/
struct filp *find_filp_by_sock_dev(dev_t dev)
{
/* See if there is a file pointer for a socket with the given socket device
 * number.
 */
  struct filp *f;

  for (f = &filp[0]; f < &filp[filp_top]; f++) {
	if (f->filp_count != 0 && f->filp_vno != NULL &&
	    S_ISSOCK(f->filp_vno->v_mode) && f->filp_vno->v_sdev == dev &&
	    f->filp_mode != FILP_CLOSED) {
		return f;
	}
  }

  return NULL;
}

/*===========================================================================*
 *				invalidate_filp				     *
 *===========================================================================*/
void invalidate_filp(struct filp *rfilp)
{
/* Invalidate filp. */

  rfilp->filp_mode = FILP_CLOSED;
}

/*===========================================================================*
 *			invalidate_filp_by_char_major			     *
 *===========================================================================*/
void invalidate_filp_by_char_major(devmajor_t major)
{
  struct filp *f;

  for (f = &filp[0]; f < &filp[filp_top]; f++) {
	if (f->filp_count != 0 && f->filp_vno != NULL) {
		if (major(f->filp_vno->v_sdev) == major &&
		    S_ISCHR(f->filp_vno->v_mode)) {
			invalidate_filp(f);
		}
	}
  }
}

/*===========================================================================*
 *			invalidate_filp_by_sock_drv			     *
 *===========================================================================*/
void invalidate_filp_by_sock_drv(unsigned int num)
{
/* Invalidate all file pointers for sockets owned by the socket driver with the
 * smap number 'num'.
 */
  struct filp *f;
  struct smap *sp;

  for (f = &filp[0]; f < &filp[filp_top]; f++) {
	if (f->filp_count != 0 && f->filp_vno != NULL) {
		if (S_ISSOCK(f->filp_vno->v_mode) &&
		    (sp = get_smap_by_dev(f->filp_vno->v_sdev, NULL)) != NULL
		    && sp->smap_num == num)
			invalidate_filp(f);
	}
  }
}

/*===========================================================================*
 *			invalidate_filp_by_endpt			     *
 *===========================================================================*/
void invalidate_filp_by_endpt(endpoint_t proc_e)
{
  struct filp *f;

  for (f = &filp[0]; f < &filp[filp_top]; f++) {
	if (f->filp_count != 0 && f->filp_vno != NULL) {
		if (f->filp_vno->v_fs_e == proc_e)
			invalidate_filp(f);
	}
  }
}

/*===========================================================================*
 *				lock_filp				     *
 *===========================================================================*/
void
lock_filp(struct filp *filp, tll_access_t locktype)
{
  struct worker_thread *org_self;
  struct vnode *vp;

  assert(filp->filp_count > 0);
  vp = filp->filp_vno;
  assert(vp != NULL);

  /* Lock vnode only if we haven't already locked it. If already locked by us,
   * we're allowed to have one additional 'soft' lock. */
  if (tll_locked_by_me(&vp->v_lock)) {
	assert(filp->filp_softlock == NULL);
	filp->filp_softlock = fp;
  } else {
	/* We have to make an exception for vnodes belonging to pipes. Even
	 * read(2) operations on pipes change the vnode and therefore require
	 * exclusive access.
	 */
	if (S_ISFIFO(vp->v_mode) && locktype == VNODE_READ)
		locktype = VNODE_WRITE;
	lock_vnode(vp, locktype);
  }

  assert(vp->v_ref_count > 0);	/* vnode still in use? */
  assert(filp->filp_vno == vp);	/* vnode still what we think it is? */

  /* First try to get filp lock right off the bat */
  if (mutex_trylock(&filp->filp_lock) != 0) {

	/* Already in use, let's wait for our turn */
	org_self = worker_suspend();

	if (mutex_lock(&filp->filp_lock) != 0)
		panic("unable to obtain lock on filp");

	worker_resume(org_self);
  }
}

/*===========================================================================*
 *				unlock_filp				     *
 *===========================================================================*/
void
unlock_filp(struct filp *filp)
{
  /* If this filp holds a soft lock on the vnode, we must be the owner */
  if (filp->filp_softlock != NULL)
	assert(filp->filp_softlock == fp);

  if (filp->filp_count > 0) {
	/* Only unlock vnode if filp is still in use */

	/* and if we don't hold a soft lock */
	if (filp->filp_softlock == NULL) {
		assert(tll_islocked(&(filp->filp_vno->v_lock)));
		unlock_vnode(filp->filp_vno);
	}
  }

  filp->filp_softlock = NULL;
  if (mutex_unlock(&filp->filp_lock) != 0)
	panic("unable to release lock on filp");
}

/*===========================================================================*
 *				unlock_filps				     *
 *===========================================================================*/
void
unlock_filps(struct filp *filp1, struct filp *filp2)
{
/* Unlock two filps that are tied to the same vnode. As a thread can lock a
 * vnode only once, unlocking the vnode twice would result in an error. */

  /* No NULL pointers and not equal */
  assert(filp1);
  assert(filp2);
  assert(filp1 != filp2);

  /* Must be tied to the same vnode and not NULL */
  assert(filp1->filp_vno == filp2->filp_vno);
  assert(filp1->filp_vno != NULL);

  if (filp1->filp_count > 0 && filp2->filp_count > 0) {
	/* Only unlock vnode if filps are still in use */
	unlock_vnode(filp1->filp_vno);
  }

  filp1->filp_softlock = NULL;
  filp2->filp_softlock = NULL;
  if (mutex_unlock(&filp2->filp_lock) != 0)
	panic("unable to release filp lock on filp2");
  if (mutex_unlock(&filp1->filp_lock) != 0)
	panic("unable to release filp lock on filp1");
}

/*===========================================================================*
 *				other_filp				     *
 *===========================================================================*/
static int
other_filp(struct vnode * vp, struct filp * f, mode_t bits)
{
/* Tell if a filp other than 'f' refers to the vnode 'vp' with one of the
 * mode bits 'bits'.
 */
  struct filp *g;

  for (g = &filp[0]; g < &filp[filp_top]; g++) {
	if (g != f && g->filp_count != 0 && g->filp_vno == vp &&
	    (g->filp_mode & bits))
		return(TRUE);
  }

  return(FALSE);
}

/*===========================================================================*
 *				close_filp				     *
 *===========================================================================*/
int
close_filp(struct filp * f, int may_suspend)
{
/* Close a file.  Will also unlock filp when done.  The 'may_suspend' flag
 * indicates whether the current process may be suspended closing a socket.
 * That is currently supported only when the user issued a close(2), and (only)
 * in that case may this function return SUSPEND instead of OK.  In all other
 * cases, this function will always return OK.  It will never return another
 * error code, for reasons explained below.
 */
  int r, rw;
  mode_t bits;
  dev_t dev;
  struct vnode *vp;

  /* Must be locked */
  assert(mutex_trylock(&f->filp_lock) == -EDEADLK);
  assert(tll_islocked(&f->filp_vno->v_lock));

  vp = f->filp_vno;

  r = OK;

  /* The select calls on the filp end before an open can use it again. */
  if (f->filp_count - 1 == 0 && f->filp_selectors > 0)
	select_filp_close(f);

  /* The watches of inotify see the close of an open file. */
  if (f->filp_count - 1 == 0)
	inotify_filp_close(f);

  if (f->filp_count - 1 == 0 && f->filp_kqueue != NULL) {
	/* A kqueue has a vnode with no device. */
	kqueue_close(f);
  } else if (f->filp_count - 1 == 0 && f->filp_inotify != NULL) {
	/* An inotify descriptor has a vnode with no device. */
	inotify_close(f);
  } else if (f->filp_count - 1 == 0 && f->filp_mode != FILP_CLOSED) {
	/* Check to see if the file is special. */
	if (S_ISCHR(vp->v_mode) || S_ISBLK(vp->v_mode) ||
	    S_ISSOCK(vp->v_mode)) {
		/* Mark the filp closed before the close of the device. A
		 * blocking close lets other threads run while this thread
		 * waits for the driver. A socket driver frees the socket ID
		 * when it handles the close, and can give the same ID to a
		 * new socket at once: make_sock_fd() must not find this filp
		 * for that ID then. The mode of the filp of a pipe stays: the
		 * code below uses it to find the end that closes.
		 */
		f->filp_mode = FILP_CLOSED;
		dev = vp->v_sdev;
		if (S_ISBLK(vp->v_mode))  {
			lock_bsf();
			if (vp->v_bfs_e == ROOT_FS_E && dev != ROOT_DEV) {
				/* Invalidate the cache unless the special is
				 * mounted. Be careful not to flush the root
				 * file system either.
				 */
				(void) req_flush(vp->v_bfs_e, dev);
			}
			unlock_bsf();

			(void) bdev_close(dev);	/* Ignore errors */
		} else if (S_ISCHR(vp->v_mode)) {
			(void) cdev_close(dev);	/* Ignore errors */
		} else {
			/*
			 * Sockets may take a while to be closed (SO_LINGER),
			 * and thus, we may issue a suspending close to a
			 * socket driver.  Getting this working for close(2) is
			 * the easy case, and that is all we support for now.
			 * However, there is also eg dup2(2), which if
			 * interrupted by a signal should technically fail
			 * without closing the file descriptor.  Then there are
			 * cases where the close should never block: process
			 * exit and close-on-exec for example.  Getting all
			 * such cases right is left to future work; currently
			 * they all perform thread-blocking socket closes and
			 * thus cause the socket to perform lingering in the
			 * background if at all.
			 */
			assert(!may_suspend || job_call_nr == VFS_CLOSE);

			if (f->filp_flags & O_NONBLOCK)
				may_suspend = FALSE;

			r = sdev_close(dev, may_suspend);

			/*
			 * Returning a non-OK error is a bad idea, because it
			 * will leave the application wondering whether closing
			 * the file descriptor actually succeeded.
			 */
			if (r != SUSPEND)
				r = OK;
		}
	}
  }

  /* If the last reader of a pipe goes, the writers get EPIPE. If the last
   * writer goes, the readers get the end of the file. Then release the
   * processes that wait or select on the other end. If a different
   * descriptor (after dup or fork) or a different filp (of a FIFO) still
   * gives the same access, the other end does not change: a select on it
   * must not return.
   */
  if (S_ISFIFO(vp->v_mode)) {
	bits = (f->filp_mode & R_BIT) ? R_BIT : W_BIT;
	if (f->filp_count == 1 && !other_filp(vp, f, bits)) {
		rw = (bits == R_BIT) ? VFS_WRITE : VFS_READ;
		release_hangup(vp, rw);
		release(vp, rw, susp_count);
	}
  }

  if (--f->filp_count == 0) {
	if (S_ISFIFO(vp->v_mode)) {
		/* Last reader or writer is going. Tell PFS about latest
		 * pipe size.
		 */
		truncate_vnode(vp, vp->v_size);
	}

	unlock_vnode(f->filp_vno);
	put_vnode(f->filp_vno);
	f->filp_vno = NULL;
	f->filp_mode = FILP_CLOSED;
	f->filp_count = 0;
  } else if (f->filp_count < 0) {
	panic("VFS: invalid filp count: %d ino %llx/%llu", f->filp_count,
	      (unsigned long long)vp->v_dev, (unsigned long long)vp->v_inode_nr);
  } else {
	unlock_vnode(f->filp_vno);
  }

  mutex_unlock(&f->filp_lock);

  return r;
}

/*===========================================================================*
 *				newcdev_fd				     *
 *===========================================================================*/
static int newcdev_fd(struct fproc *rfp, devmajor_t major,
	devminor_t minor, int flags, off_t size)
{
/* Give the process 'rfp' a new file descriptor of the character device
 * (major, minor), as an open of a cloned device does (cdev_clone()). The
 * driver of the device has the minor open already; the last close of the
 * file sends CDEV_CLOSE. 'size' is the size of the file for lseek(2) with
 * SEEK_END: a dma-buf has a fixed size, and programs get it that way.
 */
  struct vmnt *vmp;
  struct vnode *vp;
  struct filp *filp;
  struct node_details res;
  dev_t dev;
  int r, fd;

  if (minor < 0) return(EINVAL);
  dev = makedev(major, minor);

  /* Lock PFS and make the node, as make_sock_fd() does. */
  if ((vmp = find_fs(PFS_PROC_NR)) == NULL)
	panic("PFS gone");
  if ((r = lock_vmnt(vmp, VMNT_READ)) != OK)
	return(r);
  if ((vp = get_free_vnode()) == NULL) {
	unlock_vmnt(vmp);
	return(err_code);
  }
  lock_vnode(vp, VNODE_OPCL);
  if ((r = get_fd(rfp, 0, R_BIT | W_BIT, &fd, &filp)) != OK) {
	unlock_vnode(vp);
	unlock_vmnt(vmp);
	return(r);
  }
  if ((r = req_newnode(PFS_PROC_NR, rfp->fp_effuid, rfp->fp_effgid,
	RWX_MODES | I_CHAR_SPECIAL, dev, &res)) != OK) {
	unlock_filp(filp);
	unlock_vnode(vp);
	unlock_vmnt(vmp);
	return(r);
  }

  set_vnode_inode(vp, res.fs_e, res.inode_nr);
  vp->v_mode = res.fmode;
  vp->v_sdev = dev;
  vp->v_size = (size > 0) ? size : 0;
  vp->v_fs_count = 1;
  vp->v_ref_count = 1;
  vp->v_vmnt = NULL;
  vp->v_dev = NO_DEV;

  filp->filp_vno = vp;
  filp->filp_flags = O_RDWR;
  filp->filp_count = 1;

  FDT_FILP(rfp->fp_fdt, fd) = filp;
  if (flags & COPYFD_CLOEXEC)
	FDT_CLOEXEC_SET(rfp->fp_fdt, fd);

  unlock_filp(filp);	/* this also unlocks the vnode */
  unlock_vmnt(vmp);

  return(fd);
}

/*===========================================================================*
 *				get_dmap_by_caller			     *
 *===========================================================================*/
static struct dmap *get_dmap_by_caller(void)
{
/* The dmap entry of the device that the process of the caller drives, or
 * NULL. The caller can be a thread of the driver: a thread has an endpoint
 * of its own, but it shares the file descriptor table of its leader.
 */
  struct dmap *dp;
  devmajor_t major;
  int slot;

  if ((dp = get_dmap_by_endpt(who_e)) != NULL || !(fp->fp_flags & FP_THREAD))
	return(dp);
  for (major = 0; major < NR_DEVICES; major++) {
	if (dmap[major].dmap_driver == NONE ||
		isokendpt(dmap[major].dmap_driver, &slot) != OK)
		continue;
	if (fproc[slot].fp_fdt == fp->fp_fdt)
		return(&dmap[major]);
  }
  return(NULL);
}

/*===========================================================================*
 *				copyfd_cdev				     *
 *===========================================================================*/
static int copyfd_cdev(struct fproc *rfp, int fd, int what, int flags,
	off_t size)
{
/* The calls of copyfd() for the files of the caller's own character device.
 * The caller must be the driver of a major, or a thread of it.
 * COPYFD_NEWCDEV makes a file of
 * the minor 'fd' in the user process. COPYFD_CDEVMINOR gives the minor of
 * the file 'fd' of the user process, if it is a file of the device of the
 * caller. Thus the driver does not get the file itself: the driver would
 * then hold an open file of its own device, and its close would send a
 * request to the driver while the driver waits (the UDS problem of
 * COPYFD_FROM). COPYFD_CLOSE closes the file 'fd' of the user process, if
 * it is a file of the device of the caller.
 */
  struct dmap *dp;
  struct filp *rfilp;
  struct vnode *vp;
  devmajor_t major;

  if ((dp = get_dmap_by_caller()) == NULL)
	return(EPERM);
  major = (devmajor_t)(dp - dmap);

  if (what == COPYFD_NEWCDEV)
	return(newcdev_fd(rfp, major, fd, flags, size));

  if ((rfilp = get_filp2(rfp, fd, VNODE_NONE)) == NULL)
	return(err_code);
  vp = rfilp->filp_vno;
  if (vp == NULL || !S_ISCHR(vp->v_mode) || major(vp->v_sdev) != major)
	return(EBADF);
  if (what == COPYFD_CDEVMINOR)
	return(minor(vp->v_sdev));

  /* COPYFD_CLOSE. A file that the user process uses in an IOCTL stays. */
  if (rfilp->filp_ioctl_fp == rfp)
	return(EBADF);
  return(close_fd(rfp, fd, FALSE /*may_suspend*/));
}

/*
 * The most sockets of its own that a socket driver can hold in flight. Each
 * such socket also uses a socket of the driver: without a limit, sockets in
 * flight (in SCM_RIGHTS) can take all the sockets of the driver.
 */
#define SOCK_INFLIGHT_MAX	(OPEN_MAX / 2)

/* Is f a socket of the socket driver 'endpt'? */
static int own_socket(const struct filp *f, endpoint_t endpt)
{
  struct vnode *vp;
  struct smap *sp;

  return(f != NULL && (vp = f->filp_vno) != NULL && S_ISSOCK(vp->v_mode) &&
	(sp = get_smap_by_dev(vp->v_sdev, NULL)) != NULL &&
	sp->smap_endpt == endpt);
}

/* The sockets of its own that the socket driver 'rfp' holds. */
static int own_sockets(const struct fproc *rfp)
{
  int fd, n = 0;

  for (fd = fdt_next(rfp->fp_fdt, 0); fd >= 0;
      fd = fdt_next(rfp->fp_fdt, fd + 1))
	n += own_socket(fdt_filp(rfp->fp_fdt, fd), rfp->fp_endpoint);
  return(n);
}

/*===========================================================================*
 *				do_copyfd				     *
 *===========================================================================*/
int do_copyfd(void)
{
/* Copy a file descriptor between processes, or close a remote file descriptor.
 * This call is used as back-call by device drivers (UDS, VND), and is expected
 * to be used in response to either an IOCTL to VND or a SEND or RECV socket
 * request to UDS.
 */
  struct fproc *rfp;
  struct filp *rfilp;
  endpoint_t endpt;
  int r, fd, what, flags, slot;

  endpt = job_m_in.m_lsys_vfs_copyfd.endpt;
  fd = job_m_in.m_lsys_vfs_copyfd.fd;
  what = job_m_in.m_lsys_vfs_copyfd.what;

  flags = what & COPYFD_FLAGS;
  what &= ~COPYFD_FLAGS;

  if (isokendpt(endpt, &slot) != OK) return(EINVAL);
  rfp = &fproc[slot];

  /* A character driver can make and close the files of its own device
   * without other permission.
   */
  if (what == COPYFD_NEWCDEV || what == COPYFD_CDEVMINOR)
	return(copyfd_cdev(rfp, fd, what, flags,
	    job_m_in.m_lsys_vfs_copyfd.size));
  if (what == COPYFD_CLOSE && get_dmap_by_caller() != NULL &&
	(r = copyfd_cdev(rfp, fd, what, flags, 0)) != EBADF)
	return(r);

  /* This should be replaced with an ACL check. */
  if (!super_user) return(EPERM);

  /* FIXME: we should now check that the user process is indeed blocked on an
   * IOCTL or socket call, so that we can safely mess with its file
   * descriptors.  We currently do not have the necessary state to verify this,
   * so we assume that the call is always used in the right way.
   */

  /* Depending on the operation, get the file descriptor from the caller or the
   * user process.  Do not lock the filp yet: we first need to make sure that
   * locking it will not result in a deadlock.
   */
  rfilp = get_filp2((what == COPYFD_TO) ? fp : rfp, fd, VNODE_NONE);
  if (rfilp == NULL)
	return(err_code);

  /* If the filp is involved in an IOCTL by the user process, locking the filp
   * here would result in a deadlock.  This would happen if a user process
   * passes in the file descriptor to the device node on which it is performing
   * the IOCTL.  We do not allow manipulation of such device nodes.  In
   * practice, this only applies to block-special files (and thus VND), because
   * socket files (as used by UDS) are unlocked during the socket operation.
   */
  if (rfilp->filp_ioctl_fp == rfp)
	return(EBADF);

  /* Now we can safely lock the filp, copy or close it, and unlock it again. */
  lock_filp(rfilp, VNODE_READ);

  switch (what) {
  case COPYFD_FROM:
	/*
	 * The caller can be a socket driver (namely, UDS) that copies in a
	 * socket of its own, for SCM_RIGHTS. When that driver closes its last
	 * reference, sdev_close() sends the close without a wait, thus the
	 * driver and VFS do not wait for each other. A socket that is in
	 * flight in a cycle of sockets stays open until the driver closes it.
	 * EDEADLK when the driver holds SOCK_INFLIGHT_MAX of its sockets.
	 */
	if (own_socket(rfilp, who_e) && own_sockets(fp) >= SOCK_INFLIGHT_MAX) {
		r = EDEADLK;
		break;
	}
	rfp = fp;
	flags &= ~COPYFD_CLOEXEC;

	/* FALLTHROUGH */
  case COPYFD_TO:
	/* Find a free file descriptor slot in the local or remote process. */
	if ((r = get_fd(rfp, 0, 0, &fd, NULL)) == OK) {
		FDT_FILP(rfp->fp_fdt, fd) = rfilp;
		if (flags & COPYFD_CLOEXEC)
			FDT_CLOEXEC_SET(rfp->fp_fdt, fd);
		rfilp->filp_count++;
		r = fd;
	}

	break;

  case COPYFD_CLOSE:
	/* This should be used ONLY to revert a successful copy-to operation,
	 * and assumes that the filp is still in use by the caller as well.
	 */
	if (rfilp->filp_count > 1) {
		rfilp->filp_count--;
		FDT_FILP(rfp->fp_fdt, fd) = NULL;
		r = OK;
	} else
		r = EBADF;

	break;

  default:
	r = EINVAL;
  }

  unlock_filp(rfilp);

  return(r);
}

/*===========================================================================*
 *				get_pfs_fd				     *
 *===========================================================================*/
int
get_pfs_fd(int flags, int *fdp, struct filp **filpp)
{
/* Make a file descriptor of the caller with a new PFS node that has no
 * device, as make_sock_fd() does for a socket. A kqueue and an inotify
 * descriptor are such nodes. 'flags' are O_CLOEXEC and the file status
 * flags. Give the filp locked, with its vnode; the caller marks the filp
 * and unlocks it.
 */
  struct node_details res;
  struct filp *filp;
  struct vnode *vp;
  struct vmnt *vmp;
  int r, fd;

  if ((vmp = find_fs(PFS_PROC_NR)) == NULL)
	panic("PFS gone");
  if ((r = lock_vmnt(vmp, VMNT_READ)) != OK)
	return(r);

  if ((vp = get_free_vnode()) == NULL) {
	unlock_vmnt(vmp);
	return(err_code);
  }
  lock_vnode(vp, VNODE_OPCL);

  if ((r = get_fd(fp, 0, R_BIT | W_BIT, &fd, &filp)) != OK) {
	unlock_vnode(vp);
	unlock_vmnt(vmp);
	return(r);
  }

  if ((r = req_newnode(PFS_PROC_NR, fp->fp_effuid, fp->fp_effgid,
      S_IFCHR | S_IRUSR | S_IWUSR, NO_DEV, &res)) != OK) {
	unlock_filp(filp);
	unlock_vnode(vp);
	unlock_vmnt(vmp);
	return(r);
  }

  set_vnode_inode(vp, res.fs_e, res.inode_nr);
  vp->v_mode = res.fmode;
  vp->v_sdev = NO_DEV;
  vp->v_fs_count = 1;
  vp->v_ref_count = 1;
  vp->v_vmnt = NULL;
  vp->v_dev = NO_DEV;
  vp->v_size = 0;

  filp->filp_vno = vp;
  filp->filp_flags = O_RDWR | (flags & ~O_CLOEXEC);
  filp->filp_count = 1;

  FDT_FILP(fp->fp_fdt, fd) = filp;
  if (flags & O_CLOEXEC)
	FDT_CLOEXEC_SET(fp->fp_fdt, fd);

  unlock_vmnt(vmp);
  *fdp = fd;
  *filpp = filp;
  return(OK);
}
