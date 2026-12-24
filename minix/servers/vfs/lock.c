/* This file handles advisory file locking as required by POSIX.
 *
 * The entry points into this file are
 *   lock_op:	perform locking operations for FCNTL system call
 *   lock_release: release the locks of a process on a file (close)
 *   lock_revive: revive processes when a lock is released
 */

#include "fs.h"
#include <minix/com.h>
#include <minix/u64.h>
#include <fcntl.h>
#include <unistd.h>
#include <assert.h>
#include "file.h"
#include "lock.h"
#include "vnode.h"

static struct file_lock *free_locks;	/* the list of free locks */
static int max_locks;			/* the number of locks */

/*===========================================================================*
 *				init_locks				     *
 *===========================================================================*/
void init_locks(void)
{
/* Allocate the locks and put them all in the free list. */
  struct file_lock *table;
  int i, n;

  n = env_table_size(LOCKS_PARAM, LOCKS_DEFAULT, LOCKS_MIN, LOCKS_MAX,
	TRUE);
  if ((table = calloc(n, sizeof(table[0]))) == NULL)
	panic("no memory for %d file locks", n);
  for (i = 0; i < n - 1; i++)
	table[i].lock_next = &table[i + 1];
  table[n - 1].lock_next = NULL;
  free_locks = table;
  max_locks = n;
  nr_locks = 0;
}

/*===========================================================================*
 *				alloc_lock				     *
 *===========================================================================*/
static struct file_lock *alloc_lock(void)
{
/* Take a lock from the free list. Return NULL if the list is empty. */
  struct file_lock *flp;

  if ((flp = free_locks) != NULL) {
	free_locks = flp->lock_next;
	nr_locks++;
  }
  return(flp);
}

/*===========================================================================*
 *				free_lock				     *
 *===========================================================================*/
static void free_lock(struct file_lock *flp)
{
/* Put a lock in the free list. */
  flp->lock_type = 0;
  flp->lock_next = free_locks;
  free_locks = flp;
  nr_locks--;
}

/*===========================================================================*
 *				lock_op					     *
 *===========================================================================*/
int lock_op(int fd, int req, vir_bytes arg, int any_mode)
{
/* Perform the advisory locking required by POSIX. If 'any_mode' is set (a
 * lock of flock(2)), the open mode of the descriptor does not limit the
 * type of the lock: flock(2) gives an exclusive lock on a descriptor that
 * is open only for reading.
 */
  int r, ltype, unlocking, need;
  mode_t mo;
  off_t first, last;
  struct filp *f;
  struct vnode *vp;
  struct flock flock;
  struct file_lock *flp, *flp2, **flpp, *conflict;

  assert(req == F_GETLK || req == F_SETLK || req == F_SETLKW);

  f = fdt_filp(fp->fp_fdt, fd);
  assert(f != NULL);
  vp = f->filp_vno;

  /* Fetch the flock structure from user space. */
  r = sys_datacopy_wrapper(who_e, arg, VFS_PROC_NR, (vir_bytes)&flock,
      sizeof(flock));
  if (r != OK) return(EINVAL);

  /* Make some error checks. */
  ltype = flock.l_type;
  mo = f->filp_mode;
  if (ltype != F_UNLCK && ltype != F_RDLCK && ltype != F_WRLCK) return(EINVAL);
  if (req == F_GETLK && ltype == F_UNLCK) return(EINVAL);
  if (!S_ISREG(f->filp_vno->v_mode) && !S_ISBLK(f->filp_vno->v_mode))
	return(EINVAL);
  if (!any_mode && req != F_GETLK && ltype == F_RDLCK && (mo & R_BIT) == 0)
	return(EBADF);
  if (!any_mode && req != F_GETLK && ltype == F_WRLCK && (mo & W_BIT) == 0)
	return(EBADF);

  /* Compute the first and last bytes in the lock region. */
  switch (flock.l_whence) {
    case SEEK_SET:	first = 0; break;
    case SEEK_CUR:	first = f->filp_pos; break;
    case SEEK_END:	first = f->filp_vno->v_size; break;
    default:	return(EINVAL);
  }

  /* Check for overflow. */
  if (((long) flock.l_start > 0) && ((first + flock.l_start) < first))
	return(EINVAL);
  if (((long) flock.l_start < 0) && ((first + flock.l_start) > first))
	return(EINVAL);
  first = first + flock.l_start;
  last = first + flock.l_len - 1;
  if (flock.l_len == 0) last = MAX_FILE_POS;
  if (last < first) return(EINVAL);

  /* Find a lock of a different process that conflicts with the region: one
   * of the two is a write lock. The locks of the caller never conflict.
   */
  conflict = NULL;
  if (ltype != F_UNLCK) {
	for (flp = vp->v_locks; flp != NULL; flp = flp->lock_next) {
		if (flp->lock_pid == fp->fp_pid)
			continue;
		if (last < flp->lock_first || first > flp->lock_last)
			continue;
		if (ltype == F_RDLCK && flp->lock_type == F_RDLCK)
			continue;
		conflict = flp;
		break;
	}
  }

  if (req == F_GETLK) {
	if (conflict != NULL) {
		/* Report on the conflicting lock. */
		flock.l_type = conflict->lock_type;
		flock.l_whence = SEEK_SET;
		flock.l_start = conflict->lock_first;
		flock.l_len = conflict->lock_last - conflict->lock_first + 1;
		flock.l_pid = conflict->lock_pid;
	} else {
		flock.l_type = F_UNLCK;
	}

	/* Copy the flock structure back to the caller. */
	return(sys_datacopy_wrapper(VFS_PROC_NR, (vir_bytes)&flock, who_e,
	    arg, sizeof(flock)));
  }

  if (conflict != NULL) {
	if (req == F_SETLK)
		return(EAGAIN);
	/* For F_SETLKW, suspend the process. */
	fp->fp_flock.fd = fd;
	fp->fp_flock.cmd = req;
	fp->fp_flock.arg = arg;
	suspend(FP_BLOCKED_ON_FLOCK);
	return(SUSPEND);
  }

  /* The new lock replaces the locks of the caller in the region, as POSIX
   * requires: a write lock becomes a read lock, and the opposite. The locks
   * of one process do not overlap, thus at most one of them holds the
   * whole region and is split in two. Check first that the table has the
   * slots, so that a failure changes nothing.
   */
  need = (ltype != F_UNLCK);
  for (flp = vp->v_locks; flp != NULL; flp = flp->lock_next) {
	if (flp->lock_pid == fp->fp_pid && flp->lock_first < first &&
	    flp->lock_last > last) {
		need++;
		break;
	}
  }
  if (nr_locks + need > max_locks)
	return(ENOLCK);

  unlocking = 0;
  flpp = &vp->v_locks;
  while ((flp = *flpp) != NULL) {
	if (flp->lock_pid != fp->fp_pid ||
	    last < flp->lock_first || first > flp->lock_last) {
		flpp = &flp->lock_next;
		continue;
	}
	unlocking = 1;
	if (first <= flp->lock_first && last >= flp->lock_last) {
		/* The whole lock is in the region. */
		*flpp = flp->lock_next;
		free_lock(flp);
		continue;
	}
	if (first <= flp->lock_first) {
		flp->lock_first = last + 1;
	} else if (last >= flp->lock_last) {
		flp->lock_last = first - 1;
	} else {
		/* The region is in the middle of the lock: split it. */
		flp2 = alloc_lock();
		assert(flp2 != NULL);
		*flp2 = *flp;
		flp2->lock_first = last + 1;
		flp->lock_last = first - 1;
		flp->lock_next = flp2;
		flp = flp2;
	}
	flpp = &flp->lock_next;
  }

  if (ltype != F_UNLCK) {
	flp = alloc_lock();
	assert(flp != NULL);
	flp->lock_type = ltype;
	flp->lock_pid = fp->fp_pid;
	flp->lock_vnode = vp;
	flp->lock_first = first;
	flp->lock_last = last;
	flp->lock_next = vp->v_locks;
	vp->v_locks = flp;
  }

  /* A lock that went away, or became a read lock, can let a waiting
   * process continue.
   */
  if (unlocking) lock_revive();
  return(OK);
}


/*===========================================================================*
 *				lock_release				     *
 *===========================================================================*/
void lock_release(struct vnode *vp, pid_t pid)
{
/* Release all locks of process 'pid' on the file of 'vp' (close(2)). */
  struct file_lock *flp, **flpp;
  int released = 0;

  flpp = &vp->v_locks;
  while ((flp = *flpp) != NULL) {
	if (flp->lock_pid == pid) {
		*flpp = flp->lock_next;
		free_lock(flp);
		released = 1;
	} else
		flpp = &flp->lock_next;
  }

  if (released)
	lock_revive();
}

/*===========================================================================*
 *				lock_revive				     *
 *===========================================================================*/
void
lock_revive(void)
{
/* Go find all the processes that are waiting for any kind of lock and
 * revive them all.  The ones that are still blocked will block again when
 * they run.  The others will complete.  This strategy is a space-time
 * tradeoff.  Figuring out exactly which ones to unblock now would take
 * extra code, and the only thing it would win would be some performance in
 * extremely rare circumstances (namely, that somebody actually used
 * locking).
 */

  struct fproc *fptr;

  for (fptr = &fproc[0]; fptr < &fproc[NR_PROCS]; fptr++){
	if (fptr->fp_pid == PID_FREE) continue;
	if (fptr->fp_blocked_on == FP_BLOCKED_ON_FLOCK) {
		revive(fptr->fp_endpoint, 0);
	}
  }
}
