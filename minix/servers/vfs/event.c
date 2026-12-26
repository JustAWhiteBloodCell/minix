/* kqueue(2) and kevent(2).
 *
 * The entry points into this file are
 *   do_kqueue:		perform the KQUEUE system call
 *   do_kevent:		perform the KEVENT system call
 *   kqueue_ready:	a kqueue has events: wake the callers that wait
 *   kqueue_select:	give the ready operations of a kqueue for select(2)
 *   kqueue_close:	the last close of a kqueue
 *   kqueue_fd_close:	a file descriptor closes: remove its events
 *   kevent_unpause:	a signal interrupts a kevent call
 *   kqueue_vnode:	a file changes (EVFILT_VNODE)
 *   kqueue_proc_*:	a process forks, executes or exits (EVFILT_PROC)
 *   kqueue_signal:	PM sends a signal to a process (EVFILT_SIGNAL)
 *
 * A kqueue belongs to the file descriptor table that made it: the events
 * use the file descriptors of that table. fork(2) does not copy a kqueue to
 * the child. A kqueue is a filp with a character special vnode of PFS that
 * has no device; 'filp_kqueue' tells that the filp is a kqueue.
 *
 * Each kqueue has a slot in the select table of select.c. EVFILT_READ,
 * EVFILT_WRITE and EVFILT_EMPTY use the slot: the select code tells the kqueue when a file
 * descriptor becomes ready, from the replies of the drivers and from the
 * pipe code. The next kevent call arms a reported descriptor again, so the
 * events are level-triggered. Until that call, select(2) on the kqueue does
 * not see the reported descriptors.
 *
 * EV_CLEAR makes EVFILT_WRITE and EVFILT_EMPTY on a socket edge-triggered:
 * after a report, the event waits until a send on the socket ends
 * (kqueue_sock_sent()). Only a send can make the send buffer full or
 * non-empty, so the next report tells about a new change. EVFILT_READ and
 * the events on other descriptors stay level-triggered.
 *
 * EVFILT_VNODE: the VFS calls that change a file or a directory call
 * kqueue_vnode(). EVFILT_PROC: PM tells VFS about fork, exec and exit.
 * EVFILT_SIGNAL: the owner of a kqueue is the process of its descriptor
 * table. VFS tells PM which signals the kqueues of a process watch, and PM
 * tells VFS when it sends one of these signals to the process, also when
 * the process ignores the signal.
 *
 * A kevent call that must wait suspends with FP_BLOCKED_ON_KEVENT. When the
 * kqueue gets an event, or the time-out comes, VFS revives the caller, and
 * the call runs again without the changes (FP_KEVENT_RESUME).
 */

#include "fs.h"
#include <sys/event.h>
#include <sys/queue.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/u64.h>
#include <signal.h>
#include <string.h>
#include <assert.h>

#include "file.h"
#include "vnode.h"

struct knote {
  int kn_in_use;
  struct kqueue *kn_kq;
  uintptr_t kn_ident;
  uint32_t kn_filter;
  uint32_t kn_flags;		/* EV_ONESHOT, EV_CLEAR */
  uint32_t kn_sfflags;		/* filter flags of the caller */
  int64_t kn_sdata;		/* filter data of the caller */
  intptr_t kn_udata;
  int kn_disabled;		/* EV_DISABLE */
  int kn_rearm;			/* arm the descriptor after the report */
  int kn_cleared;		/* EV_CLEAR: wait for a send on the socket */
  int64_t kn_hits;		/* EVFILT_TIMER, EVFILT_SIGNAL: the count;
				 * EVFILT_USER: 1 if triggered */
  uint32_t kn_fflags;		/* EVFILT_VNODE, EVFILT_PROC: the NOTE_* */
  int64_t kn_data;		/* EVFILT_PROC: the data of the report */
  int kn_dead;			/* EVFILT_PROC: the process exited */
  struct vnode *kn_vnode;	/* EVFILT_VNODE */
  minix_timer_t kn_timer;	/* EVFILT_TIMER */
  LIST_ENTRY(knote) kn_next;
};

struct kqueue {
  int kq_in_use;
  int kq_slot;			/* slot in the select table */
  struct filp *kq_filp;
  struct fdtable *kq_fdt;	/* the descriptors of the events */
  LIST_HEAD(, knote) kq_knotes;
};

/* The kqueues and the knotes. VFS allocates them at the start
 * (init_kqueue()). A new kqueue or knote is the free one with the lowest
 * index, and no entry at or above 'kq_top' or 'knote_top' was ever in use.
 * Thus a search of the entries that are in use stops there.
 */
static struct kqueue *kqueues;
static int nr_kqueues, kq_top;
static struct knote *knotes;
static int nr_knotes, knote_top;
static int nr_vnode_knotes;	/* EVFILT_VNODE knotes in use */
static int nr_send_knotes;	/* knotes that kqueue_sock_sent() checks */
static int nr_proc_knotes;	/* EVFILT_PROC knotes in use */
static minix_timer_t wait_timers[NR_PROCS];	/* kevent time-outs */

static int knote_ops(const struct knote *kn);
static int knote_uses_fd(const struct knote *kn);
static void kqueue_signals_update(struct fproc *owner);
static void knote_drop(struct knote *kn);
static int knote_watches_send(const struct knote *kn);
static void knote_timer(int index);
static void kevent_timeout(int slot);
static void knote_user_touch(struct knote *kn, const struct kevent *kev);

/*===========================================================================*
 *				kqueue_max				     *
 *===========================================================================*/
int kqueue_max(void)
{
/* Give the number of kqueues: each needs a slot in the select table. */
  return(nr_kqueues);
}

/*===========================================================================*
 *				knote_alloc				     *
 *===========================================================================*/
static struct knote *knote_alloc(void)
{
/* Give the free knote with the lowest index, or NULL if all are in use. The
 * caller marks it as in use.
 */
  struct knote *kn;

  for (kn = &knotes[0]; kn < &knotes[nr_knotes]; kn++) {
	if (!kn->kn_in_use) {
		if (kn - knotes >= knote_top)
			knote_top = (int) (kn - knotes) + 1;
		return(kn);
	}
  }
  return(NULL);
}

/*===========================================================================*
 *				init_kqueue				     *
 *===========================================================================*/
void init_kqueue(void)
{
  int i;

  nr_kqueues = env_table_size(KQUEUES_PARAM, KQUEUES_DEFAULT, KQUEUES_MIN,
	KQUEUES_MAX, TRUE);
  nr_knotes = env_table_size(KNOTES_PARAM, KNOTES_DEFAULT, KNOTES_MIN,
	KNOTES_MAX, TRUE);
  kqueues = calloc(nr_kqueues, sizeof(kqueues[0]));
  knotes = calloc(nr_knotes, sizeof(knotes[0]));
  if (kqueues == NULL || knotes == NULL)
	panic("no memory for %d kqueues and %d knotes", nr_kqueues,
		nr_knotes);
  for (i = 0; i < nr_knotes; i++)
	init_timer(&knotes[i].kn_timer);
  for (i = 0; i < NR_PROCS; i++)
	init_timer(&wait_timers[i]);
}

/*===========================================================================*
 *				ms_to_ticks				     *
 *===========================================================================*/
static clock_t ms_to_ticks(int64_t ms)
{
/* Round up: a timer must not expire early. */
  int64_t ticks;

  ticks = (ms * system_hz + 999) / 1000;
  if (ticks < 1) ticks = 1;
  if (ticks > TMRDIFF_MAX) ticks = TMRDIFF_MAX;
  return (clock_t) ticks;
}

/*===========================================================================*
 *				do_kqueue				     *
 *===========================================================================*/
int do_kqueue(void)
{
/* Perform the kqueue1(flags) system call: make a kqueue and give its file
 * descriptor.
 */
  struct kqueue *kq;
  struct filp *filp;
  int r, fd, slot, flags;

  flags = job_m_in.m_lc_vfs_kqueue.flags;
  if (flags & ~(O_CLOEXEC | O_NONBLOCK | O_NOSIGPIPE))
	return(EINVAL);

  for (kq = &kqueues[0]; kq < &kqueues[nr_kqueues]; kq++)
	if (!kq->kq_in_use)
		break;
  if (kq >= &kqueues[nr_kqueues])
	return(ENFILE);

  if ((slot = select_kq_open(kq, fp)) < 0)
	return(slot);

  if ((r = get_pfs_fd(flags, &fd, &filp)) != OK) {
	select_kq_close(slot);
	return(r);
  }

  memset(kq, 0, sizeof(*kq));
  kq->kq_in_use = TRUE;
  if (kq - kqueues >= kq_top)
	kq_top = (int) (kq - kqueues) + 1;
  fp->fp_fdt->fd_nkqueues++;
  kq->kq_slot = slot;
  kq->kq_filp = filp;
  kq->kq_fdt = fp->fp_fdt;
  LIST_INIT(&kq->kq_knotes);
  filp->filp_kqueue = kq;

  unlock_filp(filp);	/* this also unlocks the vnode */
  return(fd);
}

/*===========================================================================*
 *				kqueue_close				     *
 *===========================================================================*/
void kqueue_close(struct filp *f)
{
/* The last file descriptor of kqueue 'f' closes. Remove its events, and let
 * the callers that wait in it continue: their call gives EBADF. This
 * function MUST NOT block its calling thread.
 */
  struct kqueue *kq = f->filp_kqueue;
  struct knote *kn;

  assert(kq != NULL && kq->kq_in_use);

  kqueue_ready(kq);	/* before the filp goes */

  while ((kn = LIST_FIRST(&kq->kq_knotes)) != NULL)
	knote_drop(kn);
  select_kq_close(kq->kq_slot);
  kq->kq_fdt->fd_nkqueues--;
  kq->kq_in_use = FALSE;
  f->filp_kqueue = NULL;
}

/*===========================================================================*
 *				kqueue_fd_table				     *
 *===========================================================================*/
int kqueue_fd_table(struct fdtable *fdt)
{
/* Tell if a kqueue belongs to file descriptor table 'fdt'. */

  return(fdt->fd_nkqueues > 0);
}

/*===========================================================================*
 *				kqueue_fd_close				     *
 *===========================================================================*/
void kqueue_fd_close(struct fdtable *fdt, int fd)
{
/* File descriptor 'fd' of table 'fdt' closes: remove its events from the
 * kqueues of the table. This function MUST NOT block its calling thread.
 */
  struct kqueue *kq;
  struct knote *kn, *next;

  if (fdt->fd_nkqueues == 0) return;
  for (kq = &kqueues[0]; kq < &kqueues[kq_top]; kq++) {
	if (!kq->kq_in_use || kq->kq_fdt != fdt) continue;
	for (kn = LIST_FIRST(&kq->kq_knotes); kn != NULL; kn = next) {
		next = LIST_NEXT(kn, kn_next);
		if (knote_uses_fd(kn) && kn->kn_ident == (uintptr_t) fd)
			knote_drop(kn);
	}
  }
}

/*===========================================================================*
 *				knote_ops				     *
 *===========================================================================*/
static int knote_ops(const struct knote *kn)
{
/* Give the select operations of an event on a file descriptor, or 0. For a
 * socket, EVFILT_READ and EVFILT_WRITE also watch the end of receive and of
 * send (EV_EOF); select_kq_add() removes these operations for other files.
 */

  switch (kn->kn_filter) {
  case EVFILT_READ:	return(SEL_RD | SEL_RDHUP);
  case EVFILT_WRITE:	return(SEL_WR | SEL_WRHUP);
  case EVFILT_EMPTY:	return(SEL_EMPTY);
  default:		return(0);
  }
}

/*===========================================================================*
 *				knote_uses_fd				     *
 *===========================================================================*/
static int knote_uses_fd(const struct knote *kn)
{
/* Check if the identifier of an event is a file descriptor. */

  return(kn->kn_filter == EVFILT_READ || kn->kn_filter == EVFILT_WRITE ||
	kn->kn_filter == EVFILT_EMPTY || kn->kn_filter == EVFILT_VNODE);
}

/*===========================================================================*
 *				kqueue_owner				     *
 *===========================================================================*/
static struct fproc *kqueue_owner(const struct kqueue *kq)
{
/* Give the process of the descriptor table of 'kq'. The table of a process
 * has the index of its process slot; its threads share the table.
 */

  return(&fproc[kq->kq_fdt - fdtable]);
}

/*===========================================================================*
 *				knote_find				     *
 *===========================================================================*/
static struct knote *knote_find(struct kqueue *kq, uintptr_t ident,
	uint32_t filter)
{
  struct knote *kn;

  LIST_FOREACH(kn, &kq->kq_knotes, kn_next)
	if (kn->kn_ident == ident && kn->kn_filter == filter)
		return(kn);
  return(NULL);
}

/*===========================================================================*
 *				knote_drop				     *
 *===========================================================================*/
static void knote_drop(struct knote *kn)
{
/* Remove an event. This function MUST NOT block its calling thread. */
  int ops;

  if ((ops = knote_ops(kn)) != 0)
	select_kq_del(kn->kn_kq->kq_slot, (int) kn->kn_ident, ops);
  if (kn->kn_filter == EVFILT_TIMER)
	cancel_timer(&kn->kn_timer);
  if (kn->kn_filter == EVFILT_VNODE)
	nr_vnode_knotes--;
  if (knote_watches_send(kn))
	nr_send_knotes--;
  if (kn->kn_filter == EVFILT_PROC)
	nr_proc_knotes--;
  LIST_REMOVE(kn, kn_next);
  kn->kn_in_use = FALSE;
  if (kn->kn_filter == EVFILT_SIGNAL)
	kqueue_signals_update(kqueue_owner(kn->kn_kq));
}

/*===========================================================================*
 *				knote_timer				     *
 *===========================================================================*/
static void knote_timer(int index)
{
/* An EVFILT_TIMER timer expires. This function MUST NOT block its calling
 * thread.
 */
  struct knote *kn;

  if (index < 0 || index >= nr_knotes) return;
  kn = &knotes[index];
  if (!kn->kn_in_use || kn->kn_filter != EVFILT_TIMER) return;

  kn->kn_hits++;
  if (!(kn->kn_flags & EV_ONESHOT))
	set_timer(&kn->kn_timer, ms_to_ticks(kn->kn_sdata), knote_timer,
	    index);
  if (!kn->kn_disabled)
	kqueue_ready(kn->kn_kq);
}

/*===========================================================================*
 *				knote_ready				     *
 *===========================================================================*/
static int knote_ready(struct knote *kn)
{
/* Check if an event has something to report. This function MUST NOT block
 * its calling thread.
 */
  int ops;

  if (kn->kn_disabled || kn->kn_cleared) return(FALSE);

  if ((ops = knote_ops(kn)) != 0)
	return((select_kq_ready(kn->kn_kq->kq_slot, (int) kn->kn_ident) &
	    (ops | SEL_ERR)) != 0);

  if (kn->kn_filter == EVFILT_VNODE || kn->kn_filter == EVFILT_PROC)
	return(kn->kn_fflags != 0);

  return(kn->kn_hits > 0);
}

/*===========================================================================*
 *				kqueue_select				     *
 *===========================================================================*/
int kqueue_select(struct kqueue *kq, int ops)
{
/* Give the operations of 'ops' that are ready on kqueue 'kq': it is
 * readable when it has an event to report. This function MUST NOT block its
 * calling thread.
 */
  struct knote *kn;

  if (!(ops & SEL_RD)) return(0);

  LIST_FOREACH(kn, &kq->kq_knotes, kn_next)
	if (knote_ready(kn))
		return(SEL_RD);
  return(0);
}

/*===========================================================================*
 *				kqueue_ready				     *
 *===========================================================================*/
void kqueue_ready(struct kqueue *kq)
{
/* Kqueue 'kq' can have an event: let the kevent calls that wait in it run
 * again, and tell select(2) callers. This function MUST NOT block its
 * calling thread.
 */
  struct fproc *rfp;
  struct filp *f;

  for (rfp = &fproc[0]; rfp < &fproc[NR_PROCS]; rfp++) {
	if (rfp->fp_pid == PID_FREE ||
	    rfp->fp_blocked_on != FP_BLOCKED_ON_KEVENT ||
	    (rfp->fp_flags & FP_REVIVED))
		continue;
	f = fdt_filp(rfp->fp_fdt, rfp->fp_kevent.fd);
	if (f != NULL && f->filp_kqueue == kq)
		revive(rfp->fp_endpoint, 0);
  }

  select_callback(kq->kq_filp, SEL_RD);
}

/*===========================================================================*
 *				kqueue_get				     *
 *===========================================================================*/
static struct kqueue *kqueue_get(int fd)
{
/* Give the kqueue of file descriptor 'fd' of the caller, or NULL with
 * 'err_code' set.
 */
  struct filp *f;
  struct kqueue *kq;

  if ((f = get_filp(fd, VNODE_READ)) == NULL)
	return(NULL);
  kq = f->filp_kqueue;
  unlock_filp(f);

  /* A kqueue that came from another process through SCM_RIGHTS does not
   * have the file descriptors of the caller.
   */
  if (kq == NULL || kq->kq_fdt != fp->fp_fdt) {
	err_code = EBADF;
	return(NULL);
  }
  return(kq);
}

/*===========================================================================*
 *				knote_attach				     *
 *===========================================================================*/
static int knote_attach(struct kqueue *kq, const struct kevent *kev)
{
/* Make the event of 'kev'. */
  struct knote *kn;
  struct vnode *vp = NULL;
  struct filp *f;
  struct fproc *rfp;
  int r, ops;

  switch (kev->filter) {
  case EVFILT_READ:
  case EVFILT_WRITE:
	break;
  case EVFILT_EMPTY:
	/* The send buffer of a socket: the socket driver tests it. */
	f = fdt_filp(kq->kq_fdt, kev->ident);
	vp = f->filp_vno;
	if (vp == NULL || !S_ISSOCK(vp->v_mode))
		return(EINVAL);
	vp = NULL;
	break;
  case EVFILT_VNODE:
	/* A file of a file system. Pipes, sockets and kqueues are PFS
	 * nodes; they have no names, so the filter does not apply.
	 */
	f = fdt_filp(kq->kq_fdt, kev->ident);
	vp = f->filp_vno;
	if (f->filp_kqueue != NULL || vp == NULL ||
	    vp->v_fs_e == PFS_PROC_NR)
		return(EINVAL);
	break;
  case EVFILT_PROC:
	if ((rfp = kqueue_find_pid((pid_t) kev->ident)) == NULL)
		return(ESRCH);
	/* The caller must be able to send a signal to the process. */
	if (fp->fp_effuid != SU_UID && fp->fp_realuid != rfp->fp_realuid &&
	    fp->fp_effuid != rfp->fp_realuid)
		return(EPERM);
	break;
  case EVFILT_SIGNAL:
	if (kev->ident < 1 || kev->ident >= _NSIG) return(EINVAL);
	break;
  case EVFILT_TIMER:
	if (kev->data <= 0) return(EINVAL);
	break;
  case EVFILT_USER:
	break;
  default:
	return(EINVAL);
  }

  if ((kn = knote_alloc()) == NULL)
	return(ENOMEM);

  kn->kn_in_use = TRUE;
  kn->kn_kq = kq;
  kn->kn_ident = kev->ident;
  kn->kn_filter = kev->filter;
  kn->kn_flags = kev->flags & (EV_ONESHOT | EV_CLEAR);
  kn->kn_sfflags = kev->fflags;
  kn->kn_sdata = kev->data;
  kn->kn_udata = kev->udata;
  kn->kn_disabled = !!(kev->flags & EV_DISABLE);
  kn->kn_rearm = FALSE;
  kn->kn_cleared = FALSE;
  kn->kn_hits = 0;
  kn->kn_fflags = 0;
  kn->kn_data = 0;
  kn->kn_dead = FALSE;
  kn->kn_vnode = vp;
  LIST_INSERT_HEAD(&kq->kq_knotes, kn, kn_next);
  if (knote_watches_send(kn))
	nr_send_knotes++;
  if (kn->kn_filter == EVFILT_USER) {
	kn->kn_sfflags = 0;
	knote_user_touch(kn, kev);
  }
  if (kn->kn_filter == EVFILT_VNODE)
	nr_vnode_knotes++;
  if (kn->kn_filter == EVFILT_PROC)
	nr_proc_knotes++;
  if (kn->kn_filter == EVFILT_SIGNAL)
	kqueue_signals_update(kqueue_owner(kq));

  if ((ops = knote_ops(kn)) != 0) {
	if (kev->ident > INT_MAX) {
		knote_drop(kn);
		return(EBADF);
	}
	/* select_kq_add() can block: 'kn' is in the list already, so that
	 * a reply of a driver finds it.
	 */
	if ((r = select_kq_add(kq->kq_slot, (int) kev->ident, ops)) != OK) {
		LIST_REMOVE(kn, kn_next);
		kn->kn_in_use = FALSE;
		return(r);
	}
  } else if (kn->kn_filter == EVFILT_TIMER) {
	set_timer(&kn->kn_timer, ms_to_ticks(kn->kn_sdata), knote_timer,
	    (int) (kn - knotes));
  }

  return(OK);
}

/*===========================================================================*
 *				knote_user_touch			     *
 *===========================================================================*/
static void knote_user_touch(struct knote *kn, const struct kevent *kev)
{
/* Apply the change 'kev' to the EVFILT_USER event 'kn': the operation of
 * NOTE_FFCTRLMASK on the flags of the event, the data, and NOTE_TRIGGER.
 * A trigger wakes the callers that wait for the kqueue.
 */
  uint32_t ffflags = kev->fflags & NOTE_FFLAGSMASK;

  switch (kev->fflags & NOTE_FFCTRLMASK) {
  case NOTE_FFAND:	kn->kn_sfflags &= ffflags; break;
  case NOTE_FFOR:	kn->kn_sfflags |= ffflags; break;
  case NOTE_FFCOPY:	kn->kn_sfflags = ffflags; break;
  default:		break;
  }
  kn->kn_sdata = kev->data;
  if (kev->fflags & NOTE_TRIGGER) {
	kn->kn_hits = 1;
	kqueue_ready(kn->kn_kq);
  }
}

/*===========================================================================*
 *				kevent_change				     *
 *===========================================================================*/
static int kevent_change(struct kqueue *kq, const struct kevent *kev)
{
/* Apply one change of the change list. */
  struct knote *kn;
  int ops;

  if (kev->filter >= EVFILT_SYSCOUNT) return(EINVAL);

  /* An event on a file descriptor needs an open descriptor. */
  if ((kev->filter == EVFILT_READ || kev->filter == EVFILT_WRITE ||
      kev->filter == EVFILT_EMPTY || kev->filter == EVFILT_VNODE) &&
      (kev->ident >= (uintptr_t)FD_TABLE_MAX ||
      fdt_filp(kq->kq_fdt, kev->ident) == NULL))
	return(EBADF);

  kn = knote_find(kq, kev->ident, kev->filter);

  if (kev->flags & EV_ADD) {
	if (kn == NULL)
		return(knote_attach(kq, kev));

	/* Change the event. */
	if (knote_watches_send(kn))
		nr_send_knotes--;
	kn->kn_flags = kev->flags & (EV_ONESHOT | EV_CLEAR);
	if (knote_watches_send(kn))
		nr_send_knotes++;
	if (kn->kn_filter != EVFILT_USER)
		kn->kn_sfflags = kev->fflags;
	kn->kn_udata = kev->udata;
	if (kn->kn_filter == EVFILT_TIMER && kev->data > 0 &&
	    kev->data != kn->kn_sdata) {
		kn->kn_sdata = kev->data;
		set_timer(&kn->kn_timer, ms_to_ticks(kn->kn_sdata),
		    knote_timer, (int) (kn - knotes));
	}
	if (!(kev->flags & EV_DISABLE))
		kn->kn_disabled = FALSE;
	/* The caller asks for the state again. */
	if (kn->kn_cleared) {
		kn->kn_cleared = FALSE;
		kn->kn_rearm = TRUE;
	}
  } else if (kn == NULL) {
	return(ENOENT);
  }

  if (kev->flags & EV_DELETE) {
	knote_drop(kn);
	return(OK);
  }
  /* A change of a user event that exists: also without EV_ADD. */
  if (kn->kn_filter == EVFILT_USER)
	knote_user_touch(kn, kev);
  if (kev->flags & EV_DISABLE)
	kn->kn_disabled = TRUE;
  if ((kev->flags & EV_ENABLE) && kn->kn_disabled) {
	kn->kn_disabled = FALSE;
	if ((ops = knote_ops(kn)) != 0)
		return(select_kq_arm(kq->kq_slot, (int) kn->kn_ident, ops));
  }
  return(OK);
}

/*===========================================================================*
 *				knote_report				     *
 *===========================================================================*/
static int knote_report(struct knote *kn, struct kevent *kev)
{
/* If event 'kn' has something to report, fill in 'kev', reset the state of
 * the event, and return TRUE. This function MUST NOT block its calling
 * thread.
 */
  struct filp *f;
  struct vnode *vp;
  int ops, ready, rd;

  if (!knote_ready(kn)) return(FALSE);

  memset(kev, 0, sizeof(*kev));
  kev->ident = kn->kn_ident;
  kev->filter = kn->kn_filter;
  kev->flags = kn->kn_flags | EV_ADD;
  kev->udata = kn->kn_udata;

  if ((ops = knote_ops(kn)) != 0) {
	rd = (kn->kn_filter == EVFILT_READ);
	ready = select_kq_ready(kn->kn_kq->kq_slot, (int) kn->kn_ident);
	select_kq_clear(kn->kn_kq->kq_slot, (int) kn->kn_ident,
	    ops | SEL_ERR);

	f = fdt_filp(kn->kn_kq->kq_fdt, kn->kn_ident);
	vp = (f != NULL) ? f->filp_vno : NULL;
	if ((kn->kn_flags & EV_CLEAR) && (ops & (SEL_WR | SEL_EMPTY)) &&
	    vp != NULL && S_ISSOCK(vp->v_mode) && !(ready & SEL_ERR)) {
		kn->kn_cleared = TRUE;
	} else
		kn->kn_rearm = TRUE;
	if (vp == NULL || f->filp_mode == FILP_CLOSED) {
		kev->flags |= EV_EOF;
	} else if (S_ISREG(vp->v_mode)) {
		/* Bytes after the file position. */
		if (rd && vp->v_size > f->filp_pos)
			kev->data = vp->v_size - f->filp_pos;
	} else if (S_ISFIFO(vp->v_mode)) {
		if (rd) {
			kev->data = vp->v_size;
			if (find_filp(vp, W_BIT) == NULL)
				kev->flags |= EV_EOF;
		} else {
			kev->data = PIPE_BUF - vp->v_size;
			if (find_filp(vp, R_BIT) == NULL)
				kev->flags |= EV_EOF;
		}
	} else if (ops == SEL_EMPTY) {
		/* No bytes stay in the send buffer. */
		kev->data = 0;
	} else {
		/* The drivers do not give a count. */
		kev->data = 1;
	}
	if (ready & (SEL_ERR | (rd ? SEL_RDHUP : SEL_WRHUP)))
		kev->flags |= EV_EOF;
  } else if (kn->kn_filter == EVFILT_VNODE) {
	kev->fflags = kn->kn_fflags;
	if (kn->kn_flags & (EV_CLEAR | EV_ONESHOT))
		kn->kn_fflags = 0;
  } else if (kn->kn_filter == EVFILT_PROC) {
	/* The filter clears its state after each report. */
	kev->fflags = kn->kn_fflags;
	kev->data = kn->kn_data;
	kev->flags |= EV_CLEAR;
	if (kn->kn_dead)
		kev->flags |= EV_EOF;
	kn->kn_fflags = 0;
	kn->kn_data = 0;
  } else if (kn->kn_filter == EVFILT_USER) {
	/* The event stays triggered until a report with EV_CLEAR. */
	kev->fflags = kn->kn_sfflags;
	kev->data = kn->kn_sdata;
	if (kn->kn_flags & EV_CLEAR)
		kn->kn_hits = 0;
  } else {
	/* EVFILT_TIMER and EVFILT_SIGNAL count, and clear the count. */
	kev->data = kn->kn_hits;
	kn->kn_hits = 0;
  }

  return(TRUE);
}

/*===========================================================================*
 *				kevent_rearm				     *
 *===========================================================================*/
static void kevent_rearm(struct kqueue *kq)
{
/* Ask the file types again which descriptors are ready. A ready bit can be
 * old: the program can read the data after the select code set the bit.
 * This applies to the descriptors that kevent reported, and to all pipes
 * and files, because their check does not wait for a driver. A driver or
 * socket answers later; its answer wakes the callers that wait. This
 * function may block its calling thread.
 */
  struct knote *kn;
  struct filp *f;
  int ops;

  LIST_FOREACH(kn, &kq->kq_knotes, kn_next) {
	if (kn->kn_disabled || knote_ops(kn) == 0) continue;
	f = fdt_filp(kq->kq_fdt, kn->kn_ident);
	if (f != NULL && f->filp_vno != NULL &&
	    (S_ISFIFO(f->filp_vno->v_mode) || S_ISREG(f->filp_vno->v_mode)))
		kn->kn_rearm = TRUE;
  }

  /* select_kq_arm() can block, and the list can change in that time: take
   * the events one at a time from the start of the list.
   */
  for (;;) {
	LIST_FOREACH(kn, &kq->kq_knotes, kn_next)
		if (kn->kn_rearm)
			break;
	if (kn == NULL)
		break;
	kn->kn_rearm = FALSE;
	ops = knote_ops(kn);
	select_kq_clear(kq->kq_slot, (int) kn->kn_ident, ops | SEL_ERR);
	(void) select_kq_arm(kq->kq_slot, (int) kn->kn_ident, ops);
  }
}

/*===========================================================================*
 *				kevent_collect				     *
 *===========================================================================*/
static int kevent_collect(struct kqueue *kq, vir_bytes eventlist,
	size_t nevents)
{
/* Copy up to 'nevents' events of 'kq' to the caller. Return the count, or
 * an error.
 */
  struct knote *kn, *next;
  struct kevent kev;
  size_t n;
  int r;

  kevent_rearm(kq);

  n = 0;
  for (kn = LIST_FIRST(&kq->kq_knotes); kn != NULL && n < nevents;
      kn = next) {
	next = LIST_NEXT(kn, kn_next);
	if (!knote_report(kn, &kev))
		continue;
	r = sys_datacopy_wrapper(SELF, (vir_bytes) &kev, who_e,
	    eventlist + n * sizeof(kev), sizeof(kev));
	if (r != OK)
		return(r);
	n++;
	if (kn->kn_flags & EV_ONESHOT)
		knote_drop(kn);
  }

  return((int) n);
}

/*===========================================================================*
 *				vnode_events_wanted			     *
 *===========================================================================*/
int vnode_events_wanted(void)
{
/* Check if a kqueue or an inotify descriptor watches a file. The VFS calls
 * use this to skip work.
 */

  return(nr_vnode_knotes > 0 || inotify_wanted());
}

/*===========================================================================*
 *				kqueue_vnode				     *
 *===========================================================================*/
void kqueue_vnode(struct vnode *vp, uint32_t hint)
{
/* The VFS call changes file 'vp' as 'hint' (NOTE_*) tells. This function
 * MUST NOT block its calling thread.
 */
  struct knote *kn;
  uint32_t hit;

  if (vp == NULL || nr_vnode_knotes == 0) return;

  for (kn = &knotes[0]; kn < &knotes[knote_top]; kn++) {
	if (!kn->kn_in_use || kn->kn_filter != EVFILT_VNODE ||
	    kn->kn_vnode != vp)
		continue;
	if ((hit = hint & kn->kn_sfflags) == 0)
		continue;
	kn->kn_fflags |= hit;
	if (!kn->kn_disabled)
		kqueue_ready(kn->kn_kq);
  }
}

/*===========================================================================*
 *				knote_watches_send			     *
 *===========================================================================*/
static int knote_watches_send(const struct knote *kn)
{
/* Check if a send can change what event 'kn' reports: EVFILT_EMPTY, and
 * EVFILT_WRITE with EV_CLEAR.
 */

  return(kn->kn_filter == EVFILT_EMPTY ||
	(kn->kn_filter == EVFILT_WRITE && (kn->kn_flags & EV_CLEAR)));
}

/*===========================================================================*
 *				kqueue_sock_sent			     *
 *===========================================================================*/
void kqueue_sock_sent(dev_t dev)
{
/* A send on socket 'dev' ended. A ready bit that the select code set before
 * the send can be old, and the EV_CLEAR events can report again. Clear the
 * ready bits, and let the next kevent call ask the socket driver again:
 * wake the callers that wait. This function MUST NOT block its calling
 * thread.
 */
  struct knote *kn;
  struct filp *f;

  if (nr_send_knotes == 0) return;

  for (kn = &knotes[0]; kn < &knotes[knote_top]; kn++) {
	if (!kn->kn_in_use || !knote_watches_send(kn))
		continue;
	f = fdt_filp(kn->kn_kq->kq_fdt, kn->kn_ident);
	if (f == NULL || f->filp_vno == NULL ||
	    !S_ISSOCK(f->filp_vno->v_mode) || f->filp_vno->v_sdev != dev)
		continue;
	kn->kn_cleared = FALSE;
	select_kq_clear(kn->kn_kq->kq_slot, (int) kn->kn_ident,
	    knote_ops(kn));
	kn->kn_rearm = TRUE;
	kqueue_ready(kn->kn_kq);
  }
}

/*===========================================================================*
 *				kqueue_find_pid				     *
 *===========================================================================*/
struct fproc *kqueue_find_pid(pid_t pid)
{
/* Give the process with ID 'pid', or NULL. The threads of a process have
 * the same ID; give the leader.
 */
  struct fproc *rfp;

  if (pid <= 0) return(NULL);
  for (rfp = &fproc[0]; rfp < &fproc[NR_PROCS]; rfp++)
	if (rfp->fp_pid == pid && !(rfp->fp_flags & FP_THREAD))
		return(rfp);
  return(NULL);
}

/*===========================================================================*
 *				knote_proc_hit				     *
 *===========================================================================*/
static void knote_proc_hit(struct knote *kn, uint32_t note, int64_t data)
{
/* Record event 'note' for EVFILT_PROC event 'kn'. This function MUST NOT
 * block its calling thread.
 */

  if (!(kn->kn_sfflags & note)) return;
  kn->kn_fflags |= note;
  kn->kn_data = data;
  if (!kn->kn_disabled)
	kqueue_ready(kn->kn_kq);
}

/*===========================================================================*
 *				kqueue_proc_fork			     *
 *===========================================================================*/
void kqueue_proc_fork(pid_t ppid, pid_t cpid)
{
/* Process 'ppid' makes child 'cpid'. With NOTE_TRACK, the kqueue also gets
 * an event for the child; it reports NOTE_CHILD with the ID of the parent.
 * This function MUST NOT block its calling thread.
 */
  struct knote *kn, *ckn;
  int i;

  if (nr_proc_knotes == 0) return;
  for (i = 0; i < knote_top; i++) {
	kn = &knotes[i];
	if (!kn->kn_in_use || kn->kn_filter != EVFILT_PROC || kn->kn_dead ||
	    kn->kn_ident != (uintptr_t) ppid)
		continue;

	knote_proc_hit(kn, NOTE_FORK, cpid);

	if (!(kn->kn_sfflags & NOTE_TRACK)) continue;

	if ((ckn = knote_alloc()) == NULL) {
		kn->kn_fflags |= NOTE_TRACKERR;
		continue;
	}
	*ckn = *kn;
	nr_proc_knotes++;
	init_timer(&ckn->kn_timer);
	ckn->kn_ident = (uintptr_t) cpid;
	ckn->kn_fflags = NOTE_CHILD;
	ckn->kn_data = ppid;
	LIST_INSERT_HEAD(&kn->kn_kq->kq_knotes, ckn, kn_next);
	if (!ckn->kn_disabled)
		kqueue_ready(ckn->kn_kq);
  }
}

/*===========================================================================*
 *				kqueue_proc_exec			     *
 *===========================================================================*/
void kqueue_proc_exec(pid_t pid)
{
/* Process 'pid' executes a new program. This function MUST NOT block its
 * calling thread.
 */
  struct knote *kn;

  if (nr_proc_knotes == 0) return;
  for (kn = &knotes[0]; kn < &knotes[knote_top]; kn++)
	if (kn->kn_in_use && kn->kn_filter == EVFILT_PROC && !kn->kn_dead &&
	    kn->kn_ident == (uintptr_t) pid)
		knote_proc_hit(kn, NOTE_EXEC, 0);
}

/*===========================================================================*
 *				kqueue_proc_exit			     *
 *===========================================================================*/
void kqueue_proc_exit(pid_t pid, int status)
{
/* Process 'pid' exits with wait status 'status'. The event reports its last
 * notes with EV_EOF, and then goes. This function MUST NOT block its calling
 * thread.
 */
  struct knote *kn;

  if (nr_proc_knotes == 0) return;
  for (kn = &knotes[0]; kn < &knotes[knote_top]; kn++) {
	if (!kn->kn_in_use || kn->kn_filter != EVFILT_PROC || kn->kn_dead ||
	    kn->kn_ident != (uintptr_t) pid)
		continue;
	kn->kn_dead = TRUE;
	kn->kn_flags |= EV_ONESHOT;
	if (kn->kn_sfflags & NOTE_EXIT) {
		kn->kn_fflags |= NOTE_EXIT;
		kn->kn_data = status;
	}
	if (kn->kn_fflags == 0)
		knote_drop(kn);		/* nothing to report */
	else if (!kn->kn_disabled)
		kqueue_ready(kn->kn_kq);
  }
}

/*===========================================================================*
 *				kqueue_signals_update			     *
 *===========================================================================*/
static void kqueue_signals_update(struct fproc *owner)
{
/* Tell PM which signals the kqueues of process 'owner' watch, and wait until PM
 * has the set. PM has more than one thread: without the reply, a kill(2) after
 * the kevent(2) can overtake this message, and the signal does not count.
 *
 * This function MUST NOT block its calling thread in worker_wait(). The wait for
 * PM is short and keeps the locks: PM never waits for VFS while it has its lock.
 */
  struct kqueue *kq;
  struct knote *kn;
  message m;
  int r;

  if (owner->fp_pid == PID_FREE) return;

  memset(&m, 0, sizeof(m));
  m.m_vfs_pm_kqsig.endpt = owner->fp_endpoint;
  sigemptyset(&m.m_vfs_pm_kqsig.set);
  for (kq = &kqueues[0]; kq < &kqueues[kq_top]; kq++) {
	if (!kq->kq_in_use || kqueue_owner(kq) != owner) continue;
	LIST_FOREACH(kn, &kq->kq_knotes, kn_next)
		if (kn->kn_filter == EVFILT_SIGNAL)
			sigaddset(&m.m_vfs_pm_kqsig.set, (int) kn->kn_ident);
  }

  if ((r = _taskcall(PM_PROC_NR, VFS_PM_KQSIGNALS, &m)) != OK)
	panic("VFS: PM does not take the signals of a kqueue: %d", r);
}

/*===========================================================================*
 *				kqueue_signal				     *
 *===========================================================================*/
void kqueue_signal(endpoint_t proc_e, int signo)
{
/* PM sends signal 'signo' to process 'proc_e'. This function MUST NOT block
 * its calling thread.
 */
  struct kqueue *kq;
  struct knote *kn;
  struct fproc *owner;
  int slot;

  if (isokendpt(proc_e, &slot) != OK) return;
  owner = &fproc[slot];

  for (kq = &kqueues[0]; kq < &kqueues[kq_top]; kq++) {
	if (!kq->kq_in_use || kqueue_owner(kq) != owner) continue;
	LIST_FOREACH(kn, &kq->kq_knotes, kn_next) {
		if (kn->kn_filter != EVFILT_SIGNAL ||
		    kn->kn_ident != (uintptr_t) signo)
			continue;
		kn->kn_hits++;
		if (!kn->kn_disabled)
			kqueue_ready(kq);
	}
  }
}

/*===========================================================================*
 *				kevent_timeout				     *
 *===========================================================================*/
static void kevent_timeout(int slot)
{
/* The time-out of a kevent call comes. This function MUST NOT block its
 * calling thread.
 */
  struct fproc *rfp;

  if (slot < 0 || slot >= NR_PROCS) return;
  rfp = &fproc[slot];
  if (rfp->fp_pid != PID_FREE && rfp->fp_blocked_on == FP_BLOCKED_ON_KEVENT)
	revive(rfp->fp_endpoint, 0);
}

/*===========================================================================*
 *				kevent_unpause				     *
 *===========================================================================*/
void kevent_unpause(void)
{
/* A signal interrupts the kevent call of the current process. */

  cancel_timer(&wait_timers[fp - fproc]);
}

/*===========================================================================*
 *				do_kevent				     *
 *===========================================================================*/
int do_kevent(void)
{
/* Perform the kevent(kq, changelist, nchanges, eventlist, nevents, timeout)
 * system call.
 */
  struct kqueue *kq;
  struct kevent kev;
  struct timespec ts;
  vir_bytes changelist, eventlist, timeout;
  size_t i, nchanges, nevents, nout;
  clock_t now, deadline, ticks;
  int r, fd, slot, has_deadline, poll;

  fd = job_m_in.m_lc_vfs_kevent.fd;
  changelist = job_m_in.m_lc_vfs_kevent.changelist;
  nchanges = job_m_in.m_lc_vfs_kevent.nchanges;
  eventlist = job_m_in.m_lc_vfs_kevent.eventlist;
  nevents = job_m_in.m_lc_vfs_kevent.nevents;
  timeout = job_m_in.m_lc_vfs_kevent.timeout;
  slot = (int) (fp - fproc);
  now = getticks();
  has_deadline = FALSE;
  deadline = 0;
  poll = FALSE;

  if (fp->fp_flags & FP_KEVENT_RESUME) {
	/* The call runs again after a wake-up: the changes are done. */
	fp->fp_flags &= ~FP_KEVENT_RESUME;
	cancel_timer(&wait_timers[slot]);
	has_deadline = fp->fp_kevent.has_deadline;
	deadline = fp->fp_kevent.deadline;
	nchanges = 0;
	timeout = 0;
  }

  if ((kq = kqueue_get(fd)) == NULL)
	return(err_code);

  if (timeout != 0) {
	if ((r = sys_datacopy_wrapper(who_e, timeout, SELF, (vir_bytes) &ts,
	    sizeof(ts))) != OK)
		return(r);
	if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000L)
		return(EINVAL);
	if (ts.tv_sec == 0 && ts.tv_nsec == 0)
		poll = TRUE;
	else {
		/* Round up: the call must not return before the time-out. */
		if (ts.tv_sec >= (TMRDIFF_MAX - 1) / system_hz)
			ticks = TMRDIFF_MAX;
		else
			ticks = ts.tv_sec * system_hz +
			    ((uint64_t) ts.tv_nsec * system_hz + 999999999) /
			    1000000000;
		has_deadline = TRUE;
		deadline = now + ticks;
	}
  }

  /* Apply the changes. An error goes to the event list as an EV_ERROR
   * event if the list has space; else the call fails.
   */
  nout = 0;
  for (i = 0; i < nchanges; i++) {
	if ((r = sys_datacopy_wrapper(who_e, changelist + i * sizeof(kev),
	    SELF, (vir_bytes) &kev, sizeof(kev))) != OK)
		return(r);
	if ((r = kevent_change(kq, &kev)) == OK)
		continue;
	if (nout >= nevents)
		return(r);
	kev.flags = EV_ERROR;
	kev.data = -r;		/* the error codes of VFS are negative */
	if ((r = sys_datacopy_wrapper(SELF, (vir_bytes) &kev, who_e,
	    eventlist + nout * sizeof(kev), sizeof(kev))) != OK)
		return(r);
	nout++;
  }

  /* The changes can block. A kqueue that closed in that time is gone. */
  if ((kq = kqueue_get(fd)) == NULL)
	return(err_code);

  if (nout < nevents) {
	if ((r = kevent_collect(kq, eventlist + nout * sizeof(kev),
	    nevents - nout)) < 0)
		return(r);
	nout += r;
  }

  if (nout > 0 || nevents == 0 || poll)
	return((int) nout);
  if (has_deadline && (int) (deadline - getticks()) <= 0)
	return(0);

  /* Wait. kqueue_ready() or the time-out revives the caller. */
  fp->fp_kevent.fd = fd;
  fp->fp_kevent.eventlist = eventlist;
  fp->fp_kevent.nevents = nevents;
  fp->fp_kevent.has_deadline = has_deadline;
  fp->fp_kevent.deadline = deadline;
  if (has_deadline)
	set_timer(&wait_timers[slot], deadline - getticks(), kevent_timeout,
	    slot);
  suspend(FP_BLOCKED_ON_KEVENT);
  return(SUSPEND);
}
