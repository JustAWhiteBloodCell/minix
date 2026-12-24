/* This file handles advisory file locking as required by POSIX.
 *
 * The entry points into this file are
 *   lock_op:	perform locking operations for FCNTL system call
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
  int r, ltype, unlocking, need, free_slots;
  mode_t mo;
  off_t first, last;
  struct filp *f;
  struct flock flock;
  struct file_lock *flp, *flp2, *conflict;

  assert(req == F_GETLK || req == F_SETLK || req == F_SETLKW);

  f = fp->fp_fdt->fd_filp[fd];
  assert(f != NULL);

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
	for (flp = &file_lock[0]; flp < &file_lock[NR_LOCKS]; flp++) {
		if (flp->lock_type == 0 || flp->lock_vnode != f->filp_vno ||
		    flp->lock_pid == fp->fp_pid)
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
  free_slots = NR_LOCKS - nr_locks;
  for (flp = &file_lock[0]; flp < &file_lock[NR_LOCKS]; flp++) {
	if (flp->lock_type != 0 && flp->lock_vnode == f->filp_vno &&
	    flp->lock_pid == fp->fp_pid && flp->lock_first < first &&
	    flp->lock_last > last) {
		need++;
		break;
	}
  }
  if (need > free_slots)
	return(ENOLCK);

  unlocking = 0;
  for (flp = &file_lock[0]; flp < &file_lock[NR_LOCKS]; flp++) {
	if (flp->lock_type == 0 || flp->lock_vnode != f->filp_vno ||
	    flp->lock_pid != fp->fp_pid)
		continue;
	if (last < flp->lock_first || first > flp->lock_last)
		continue;
	unlocking = 1;
	if (first <= flp->lock_first && last >= flp->lock_last) {
		flp->lock_type = 0;	/* the whole lock is in the region */
		nr_locks--;
	} else if (first <= flp->lock_first) {
		flp->lock_first = last + 1;
	} else if (last >= flp->lock_last) {
		flp->lock_last = first - 1;
	} else {
		/* The region is in the middle of the lock: split it. */
		for (flp2 = &file_lock[0]; flp2->lock_type != 0; flp2++)
			;
		*flp2 = *flp;
		flp2->lock_first = last + 1;
		flp->lock_last = first - 1;
		nr_locks++;
	}
  }

  if (ltype != F_UNLCK) {
	for (flp = &file_lock[0]; flp->lock_type != 0; flp++)
		;
	flp->lock_type = ltype;
	flp->lock_pid = fp->fp_pid;
	flp->lock_vnode = f->filp_vno;
	flp->lock_first = first;
	flp->lock_last = last;
	nr_locks++;
  }

  /* A lock that went away, or became a read lock, can let a waiting
   * process continue.
   */
  if (unlocking) lock_revive();
  return(OK);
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
