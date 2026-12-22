#include "fs.h"
#include <string.h>
#include <assert.h>

static void *worker_main(void *arg);
static void worker_sleep(void);
static int worker_sleep_pool(void);
static void worker_wake(struct worker_thread *worker);

/* The worker threads for services. A process that waits for a file system or a
 * driver keeps its worker. That service can need VFS to continue: vnd reads and
 * writes a file for each block. Thus the work of processes that are not services
 * leaves NR_SRV_WTHREADS workers free. The call of a service can wait for a
 * second service that needs VFS too (the file of vnd is on a disk of a second
 * vnd): then each service needs a worker at the same time. A service makes one
 * call at a time, and there are 8 instances of vnd: one worker for each is
 * sufficient. If no worker is free, the work of a service goes first when one
 * becomes free.
 */
static unsigned int pending;		/* processes with pending work */
static unsigned int pending_srv;	/* those with FP_PENDING_SRV */
static unsigned int busy;
static int block_all;
static int pool_wait;			/* idle workers receive requests */

#define ASSERTW(w) assert((w) >= &workers[0] && (w) < &workers[NR_WTHREADS])

/*===========================================================================*
 *				worker_init				     *
 *===========================================================================*/
void worker_init(void)
{
/* Initialize worker threads */
  struct worker_thread *wp;
  int i;

  pending = 0;
  pending_srv = 0;
  busy = 0;
  block_all = FALSE;

  for (i = 0; i < NR_WTHREADS; i++) {
	wp = &workers[i];

	wp->w_tid = i;
	wp->w_fp = NULL;		/* Mark not in use */
	wp->w_next = NULL;
	wp->w_task = NONE;
	wp->w_fs_task = NONE;
	if (mutex_init(&wp->w_event_mutex, NULL) != 0)
		panic("failed to initialize mutex");
	if (cond_init(&wp->w_event, NULL) != 0)
		panic("failed to initialize condition variable");
	if (thread_start(&wp->w_vt, worker_main, (void *) wp) != 0)
		panic("unable to start thread");
  }

  /* Let all threads get ready to accept work. */
  worker_yield();
}

/*===========================================================================*
 *				worker_cleanup				     *
 *===========================================================================*/
void worker_cleanup(void)
{
/* Clean up worker threads, reversing the actions of worker_init() such that
 * we can safely call worker_init() again later. All worker threads are
 * expected to be idle already. Used for live updates, because transferring
 * the thread stacks from one version to another is currently not feasible.
 */
  struct worker_thread *wp;
  int i;

  assert(worker_idle());

  /* First terminate all threads. */
  for (i = 0; i < NR_WTHREADS; i++) {
	wp = &workers[i];

	assert(wp->w_fp == NULL);

	/* Waking up the thread with no w_fp will cause it to exit. */
	worker_wake(wp);
  }

  worker_yield();

  /* Then clean up their resources. */
  for (i = 0; i < NR_WTHREADS; i++) {
	wp = &workers[i];

#ifdef VFS_KERNEL_THREADS
	panic("worker_cleanup: VFS does not end its kernel threads");
#else
	if (mthread_join(wp->w_vt.vt_tid, NULL) != 0)
		panic("worker_cleanup: could not join thread %d", i);
#endif
	if (cond_destroy(&wp->w_event) != 0)
		panic("failed to destroy condition variable");
	if (mutex_destroy(&wp->w_event_mutex) != 0)
		panic("failed to destroy mutex");
  }

  memset(workers, 0, sizeof(workers));
}

/*===========================================================================*
 *				worker_idle				     *
 *===========================================================================*/
int worker_idle(void)
{
/* Return whether all worker threads are idle. */

  return (pending == 0 && busy == 0);
}

/*===========================================================================*
 *				worker_assign				     *
 *===========================================================================*/
static void worker_assign(struct fproc *rfp)
{
/* Assign the work for the given process to a free thread. The caller must
 * ensure that there is in fact at least one free thread.
 */
  struct worker_thread *worker;
  int i;

  /* The worker that received the request does the work: the caller gave
   * its priority to that worker.
   */
  if (taker != NULL && taker->w_fp == NULL) {
	rfp->fp_worker = taker;
	taker->w_fp = rfp;
	busy++;
	return;
  }

  /* Find a free worker thread. */
  for (i = 0; i < NR_WTHREADS; i++) {
	worker = &workers[i];

	if (worker->w_fp == NULL)
		break;
  }
  assert(worker != NULL);

  /* Assign work to it. */
  rfp->fp_worker = worker;
  worker->w_fp = rfp;
  busy++;

  worker_wake(worker);
}

/*===========================================================================*
 *				worker_call_shared			     *
 *===========================================================================*/
int worker_call_shared(const message *m_ptr)
{
/* Tell if the message is a call that can run in shared mode (threads.h). */

  switch (m_ptr->m_type) {
  case VFS_READ:
  case VFS_WRITE:
  case VFS_LSEEK:
  case VFS_CLOSE:
  case VFS_FSTAT:
  case VFS_FCNTL:
  case VFS_GETDENTS:
  case VFS_RLIMIT:
  case VFS_OPEN:
  case VFS_STAT:
  case VFS_LSTAT:
  case VFS_ACCESS:
	return TRUE;
  default:
	return FALSE;
  }
}

/*===========================================================================*
 *				worker_take_call			     *
 *===========================================================================*/
int worker_take_call(struct worker_thread *worker, const message *m_ptr)
{
/* The worker received the call of a user process in shared mode. Give the call
 * to the worker, as worker_start() does. Return FALSE if the call needs
 * exclusive mode: the caller is a service, there is other work for the
 * process, or the free workers are for services (worker_try_activate()).
 */
  struct fproc *rfp;
  int slot;

  slot = _ENDPOINT_P(m_ptr->m_source);
  if (slot < 0 || slot >= NR_PROCS)
	return FALSE;
  rfp = &fproc[slot];
  if (rfp->fp_endpoint != m_ptr->m_source || rfp->fp_pid == PID_FREE ||
      (rfp->fp_flags & (FP_SRV_PROC | FP_PENDING | FP_PM_WORK | FP_REVIVED |
      FP_SDEV_REPLY)) || rfp->fp_worker != NULL || rfp->fp_func != NULL)
	return FALSE;
  if (block_all || pending > 0 || worker->w_fp != NULL)
	return FALSE;
  if (__sync_add_and_fetch(&busy, 1) > NR_WTHREADS - NR_SRV_WTHREADS) {
	__sync_fetch_and_sub(&busy, 1);
	return FALSE;
  }
  rfp->fp_msg = *m_ptr;
  rfp->fp_func = do_work;
  rfp->fp_worker = worker;
  worker->w_fp = rfp;
  return TRUE;
}

/*===========================================================================*
 *				worker_needs_exclusive			     *
 *===========================================================================*/
static int worker_needs_exclusive(void)
{
/* The call of the worker is done. Tell if the work that comes next needs
 * exclusive mode: work for the same process, a thread that waits for the
 * process, or the work of a worker that becomes idle (worker_get_work(),
 * worker_main_work()).
 */
  return ((fp->fp_flags & (FP_SDEV_REPLY | FP_PM_WORK)) ||
	mutex_has_waiters(&fp->fp_lock) || pending > 0 || sending != 0 ||
	reviving != 0);
}

/*===========================================================================*
 *				worker_pool				     *
 *===========================================================================*/
void worker_pool(void)
{
/* From now on, an idle worker receives the requests for VFS while it waits
 * for work (worker_sleep_pool()). The main thread calls this function when
 * VFS has started. Wake the workers that already wait in worker_sleep(),
 * which receives no requests: worker_get_work() then waits in the pool.
 */
  int i;

  pool_wait = TRUE;
  for (i = 0; i < NR_WTHREADS; i++)
	if (workers[i].w_fp == NULL)
		worker_wake(&workers[i]);
}

/*===========================================================================*
 *				worker_may_do_pending			     *
 *===========================================================================*/
static int worker_may_do_pending(void)
{
/* Return whether there is a free thread that may do pending work. This is true
 * only if there is pending work at all, and there is a free thread for it (the
 * work of a service can use each thread), and VFS is currently processing new
 * requests at all (this may not be true during initialization).
 */

  /* Ordered by likelihood to be false. */
  return (pending > 0 &&
	worker_available() > (pending_srv > 0 ? 0 : NR_SRV_WTHREADS) &&
	!block_all);
}

/*===========================================================================*
 *				worker_take_pending			     *
 *===========================================================================*/
static struct fproc *worker_take_pending(void)
{
/* Take a process with pending work: a process with work of a service, if there
 * is one. The caller has tested worker_may_do_pending().
 */
  struct fproc *rfp;
  int flag = (pending_srv > 0 ? FP_PENDING_SRV : FP_PENDING);

  for (rfp = &fproc[0]; rfp < &fproc[NR_PROCS]; rfp++) {
	if (!(rfp->fp_flags & flag))
		continue;
	assert(pending > 0);
	pending--;
	if (rfp->fp_flags & FP_PENDING_SRV)
		pending_srv--;
	rfp->fp_flags &= ~(FP_PENDING | FP_PENDING_SRV);
	return rfp;
  }
  panic("Pending work inconsistency");
}

/*===========================================================================*
 *				worker_allow				     *
 *===========================================================================*/
void worker_allow(int allow)
{
/* Allow or disallow workers to process new work. If disallowed, any new work
 * will be stored as pending, even when there are free worker threads. There is
 * no facility to stop active workers. To be used only during initialization!
 */
  block_all = !allow;

  /* Assign any pending work to workers. */
  while (worker_may_do_pending())
	worker_assign(worker_take_pending());
}

/*===========================================================================*
 *				worker_get_work				     *
 *===========================================================================*/
static int worker_get_work(void)
{
/* Find new work to do. Work can be 'queued', 'pending', or absent. In the
 * latter case wait for new work to come in. Return TRUE if there is work to
 * do, or FALSE if the current thread is requested to shut down.
 */
  struct fproc *rfp;

  assert(self->w_fp == NULL);

  /* Is there pending work, and should we do it? */
  if (worker_may_do_pending()) {
	rfp = worker_take_pending();
	self->w_fp = rfp;
	rfp->fp_worker = self;
	busy++;
	return TRUE;
  }

  /* Wait for work to come to us */
  if (!pool_wait) {
	worker_sleep();
	if (self->w_fp != NULL)
		return TRUE;
	if (!pool_wait)
		return FALSE;
  }
  while (!worker_sleep_pool()) {
	if (worker_may_do_pending())
		return worker_get_work();
  }
  return TRUE;
}

/*===========================================================================*
 *				worker_available			     *
 *===========================================================================*/
int worker_available(void)
{
/* Return the number of threads that are available, including the threads for
 * services.
 */

  return(NR_WTHREADS - busy);
}

/*===========================================================================*
 *				worker_main				     *
 *===========================================================================*/
static void *worker_main(void *arg)
{
/* Worker thread main loop */

  self = (struct worker_thread *) arg;
  ASSERTW(self);

  while (worker_get_work()) {

	fp = self->w_fp;

	/* Lock the process. A reboot can borrow the process before that
	 * (worker_borrow_proc()).
	 */
	lock_proc(fp);
	assert(fp->fp_worker == self);

	/* The following two blocks could be run in a loop until both the
	 * conditions are no longer met, but it is currently impossible that
	 * more normal work is present after postponed PM work has been done.
	 */

	/* Perform normal work, if any. */
	if (fp->fp_func != NULL) {
		self->w_m_in = fp->fp_msg;
		err_code = OK;

		fp->fp_func();

		fp->fp_func = NULL;	/* deliberately unset AFTER the call */
	}

	/* Change to exclusive mode now, if it is necessary: after this
	 * point, no other thread can run until the worker is idle.
	 */
	if (worker_needs_exclusive())
		(void) thread_exclusive();

	/* Resume a socket call that a socket driver replied to. */
	if (fp->fp_flags & FP_SDEV_REPLY)
		sdev_reply_deferred();

	/* Perform postponed PM work, if any. */
	if (fp->fp_flags & FP_PM_WORK) {
		self->w_m_in = fp->fp_pm_msg;

		service_pm_postponed();

		fp->fp_flags &= ~FP_PM_WORK;
	}

	/* The socket driver can reply while the PM work runs. */
	if (fp->fp_flags & FP_SDEV_REPLY)
		sdev_reply_deferred();

	/* Perform cleanup actions. */
	thread_cleanup();

	unlock_proc(fp);

	fp->fp_worker = NULL;
	self->w_fp = NULL;
	assert(busy > 0);
	__sync_fetch_and_sub(&busy, 1);
  }

  thread_end();
  return(NULL);
}

/*===========================================================================*
 *				worker_can_start			     *
 *===========================================================================*/
int worker_can_start(struct fproc *rfp)
{
/* Return whether normal (non-PM) work can be started for the given process.
 * This function is used to serialize invocation of "special" procedures, and
 * not entirely safe for other cases, as explained in the comments below.
 */
  int is_pending, is_active, has_normal_work;

  is_pending = (rfp->fp_flags & FP_PENDING);
  is_active = (rfp->fp_worker != NULL);
  has_normal_work = (rfp->fp_func != NULL);

  /* If there is no work scheduled for the process, we can start work. */
  if (!is_pending && !is_active) return TRUE;

  /* If there is already normal work scheduled for the process, we cannot add
   * more, since we support only one normal job per process.
   */
  if (has_normal_work) return FALSE;

  /* If this process has pending PM work but no normal work, we can add the
   * normal work for execution before the worker will start.
   */
  if (is_pending) return TRUE;

  /* However, if a worker is active for PM work, we cannot add normal work
   * either, because the work will not be considered. For this reason, we can
   * not use this function for processes that can possibly get postponed PM
   * work. It is still safe for core system processes, though.
   */
  return FALSE;
}

/*===========================================================================*
 *				worker_try_activate			     *
 *===========================================================================*/
static void worker_try_activate(struct fproc *rfp, int is_srv)
{
/* See if we can wake up a thread to do the work scheduled for the given
 * process. If not, mark the process as having pending work for later.
 */
  int needed;

  /* Use the threads for services only for the work of a service. */
  needed = is_srv ? 1 : 1 + NR_SRV_WTHREADS;

  /* Also make sure that doing new work is allowed at all right now, which may
   * not be the case during VFS initialization. We do always allow callback
   * calls, i.e., calls of services: the initialization can wait for the
   * service.
   */
  if (needed <= worker_available() && (!block_all || is_srv)) {
	worker_assign(rfp);
  } else {
	rfp->fp_flags |= FP_PENDING;
	pending++;
	if (is_srv) {
		rfp->fp_flags |= FP_PENDING_SRV;
		pending_srv++;
	}
  }
}

/*===========================================================================*
 *				worker_start				     *
 *===========================================================================*/
void worker_start(struct fproc *rfp, void (*func)(void), message *m_ptr,
	int is_srv)
{
/* Schedule work to be done by a worker thread. The work is bound to the given
 * process. If a function pointer is given, the work is considered normal work,
 * and the function will be called to handle it. If the function pointer is
 * NULL, the work is considered postponed PM work, and service_pm_postponed
 * will be called to handle it. The input message will be a copy of the given
 * message. 'is_srv' tells that this is the call of a service: it may use the
 * worker threads for services.
 */
  int is_pm_work, is_pending, is_active, has_normal_work, has_pm_work;

  assert(rfp != NULL);

  is_pm_work = (func == NULL);
  is_pending = (rfp->fp_flags & FP_PENDING);
  is_active = (rfp->fp_worker != NULL);
  has_normal_work = (rfp->fp_func != NULL);
  has_pm_work = (rfp->fp_flags & FP_PM_WORK);

  /* Sanity checks. If any of these trigger, someone messed up badly! */
  if (is_pending || is_active) {
	if (is_pending && is_active)
		panic("work cannot be both pending and active");

	/* The process cannot make more than one call at once. */
	if (!is_pm_work && has_normal_work)
		panic("process %d has two calls (%x, %x from %d); flags %x, "
			"worker %d", rfp->fp_endpoint, rfp->fp_msg.m_type,
			m_ptr->m_type, m_ptr->m_source, rfp->fp_flags,
			rfp->fp_worker != NULL ? rfp->fp_worker->w_tid : -1);

	/* PM will not send more than one job per process to us at once. */
	if (is_pm_work && has_pm_work)
		panic("got two calls from PM (%x, %x)",
			rfp->fp_pm_msg.m_type, m_ptr->m_type);

	/* Despite PM's sys_delay_stop() system, it is possible that normal
	 * work (in particular, do_pending_pipe) arrives after postponed PM
	 * work has been scheduled for execution, so we don't check for that.
	 */
#if 0
	printf("VFS: adding %s work to %s thread\n",
		is_pm_work ? "PM" : "normal",
		is_pending ? "pending" : "active");
#endif
  } else {
	/* Some cleanup step forgotten somewhere? */
	if (has_normal_work || has_pm_work)
		panic("worker administration error");
  }

  /* Save the work to be performed. */
  if (!is_pm_work) {
	rfp->fp_msg = *m_ptr;
	rfp->fp_func = func;
  } else {
	rfp->fp_pm_msg = *m_ptr;
	rfp->fp_flags |= FP_PM_WORK;
  }

  /* If we have not only added to existing work, go look for a free thread.
   * Note that we won't be using a thread for services for normal work if there is
   * already PM work pending, but that situation will never occur in practice.
   */
  if (!is_pending && !is_active)
	worker_try_activate(rfp, is_srv);
}

/*===========================================================================*
 *				worker_yield				     *
 *===========================================================================*/
void worker_yield(void)
{
/* Yield to all worker threads. To be called from the main thread only. */

  thread_yield();

  self = NULL;
}

/*===========================================================================*
 *				worker_sleep				     *
 *===========================================================================*/
static void worker_sleep(void)
{
  struct worker_thread *worker = self;
  ASSERTW(worker);
  if (mutex_lock(&worker->w_event_mutex) != 0)
	panic("unable to lock event mutex");
  if (cond_wait(&worker->w_event, &worker->w_event_mutex) != 0)
	panic("could not wait on conditional variable");
  if (mutex_unlock(&worker->w_event_mutex) != 0)
	panic("unable to unlock event mutex");
  self = worker;
}

/*===========================================================================*
 *				worker_sleep_pool			     *
 *===========================================================================*/
static int worker_sleep_pool(void)
{
/* Wait for work, and receive a request for VFS in the meantime. Handle the
 * request as the main thread does: the work for it comes to this worker
 * (worker_assign()). Return TRUE if the worker has work.
 */
  struct worker_thread *worker = self;
  message m;
  int r, status;

  ASSERTW(worker);

  /* First the work of the main thread. */
  taker = worker;
  self = NULL;
  worker_main_work();
  taker = NULL;
  self = worker;
  if (worker->w_fp != NULL)
	return TRUE;

  if (mutex_lock(&worker->w_event_mutex) != 0)
	panic("unable to lock event mutex");
  if ((r = cond_wait_pool(&worker->w_event, &worker->w_event_mutex, &m,
      &status)) < 0)
	panic("could not wait on conditional variable: %d", r);
  if (mutex_unlock(&worker->w_event_mutex) != 0)
	panic("unable to unlock event mutex");
  if (r == 1 && !thread_is_shared()) {
	taker = worker;
	self = NULL;
	worker_dispatch(&m, status);
	taker = NULL;
  }
  self = worker;
  return (worker->w_fp != NULL);
}

/*===========================================================================*
 *				worker_wake				     *
 *===========================================================================*/
static void worker_wake(struct worker_thread *worker)
{
/* Signal a worker to wake up */
  ASSERTW(worker);
  if (mutex_lock(&worker->w_event_mutex) != 0)
	panic("unable to lock event mutex");
  if (cond_signal(&worker->w_event) != 0)
	panic("unable to signal conditional variable");
  if (mutex_unlock(&worker->w_event_mutex) != 0)
	panic("unable to unlock event mutex");
}

/*===========================================================================*
 *				worker_suspend				     *
 *===========================================================================*/
struct worker_thread *worker_suspend(void)
{
/* Suspend the current thread, saving certain thread variables. Return a
 * pointer to the thread's worker structure for later resumption.
 */

  ASSERTW(self);
  assert(fp != NULL);
  assert(self->w_fp == fp);

  self->w_err_code = err_code;

  return self;
}

/*===========================================================================*
 *				worker_resume				     *
 *===========================================================================*/
void worker_resume(struct worker_thread *org_self)
{
/* Resume the current thread after suspension, restoring thread variables. */

  ASSERTW(org_self);

  self = org_self;

  fp = self->w_fp;
  assert(fp != NULL);

  err_code = self->w_err_code;
}

/*===========================================================================*
 *				worker_wait				     *
 *===========================================================================*/
void worker_wait(void)
{
/* Put the current thread to sleep until woken up by the main thread. */

  (void) worker_suspend(); /* worker_sleep already saves and restores 'self' */

  worker_sleep();

  /* We continue here after waking up */
  worker_resume(self);
  assert(self->w_next == NULL);
}

/*===========================================================================*
 *				worker_signal				     *
 *===========================================================================*/
void worker_signal(struct worker_thread *worker)
{
  ASSERTW(worker);		/* Make sure we have a valid thread */
  worker_wake(worker);
}

/*===========================================================================*
 *				worker_stop				     *
 *===========================================================================*/
void worker_stop(struct worker_thread *worker)
{
  ASSERTW(worker);		/* Make sure we have a valid thread */
  /* This thread is communicating with a driver or file server */
  if (worker->w_drv_sendrec != NULL) {			/* Driver */
	assert(worker->w_task != NONE);
	worker->w_drv_sendrec->m_type = EIO;
	worker->w_drv_sendrec = NULL;
  } else if (worker->w_sendrec != NULL) {		/* FS */
	/* worker->w_task may be NONE if the FS message was still queued */
	worker->w_sendrec->m_type = EIO;
	worker->w_sendrec = NULL;
  } else
	panic("reply storage consistency error");	/* Oh dear */
  worker_wake(worker);
}

/*===========================================================================*
 *				worker_stop_by_endpt			     *
 *===========================================================================*/
void worker_stop_by_endpt(endpoint_t proc_e)
{
  struct worker_thread *worker;
  int i;

  if (proc_e == NONE) return;

  for (i = 0; i < NR_WTHREADS; i++) {
	worker = &workers[i];
	if (worker->w_fp == NULL || worker->w_task != proc_e)
		continue;
	/* A worker keeps 'w_task' after its reply until it runs again. If it
	 * waits for no reply, there is nothing to stop.
	 */
	if (worker->w_drv_sendrec == NULL && worker->w_sendrec == NULL)
		continue;
	worker_stop(worker);
  }
}

/*===========================================================================*
 *				worker_get				     *
 *===========================================================================*/
struct worker_thread *worker_get(thread_t worker_tid)
{
  if (worker_tid < 0 || worker_tid >= NR_WTHREADS)
	return(NULL);
  return(&workers[worker_tid]);
}

/*===========================================================================*
 *				worker_dump				     *
 *===========================================================================*/
void worker_dump(void)
{
/* Print the state of the worker threads. Workers with the same state share
 * one line, so that the dump after a panic does not push the panic message
 * off a text console of 25 lines.
 */
  struct worker_thread *wp;
  endpoint_t proc, waits;
  int i, first, call;
  const char *what;

  for (i = first = 0; i < NR_WTHREADS; i++) {
	wp = &workers[i];
	proc = wp->w_fp != NULL ? wp->w_fp->fp_endpoint : NONE;
	call = wp->w_fp != NULL ? wp->w_m_in.m_type : 0;
	waits = wp->w_fs_task != NONE ? wp->w_fs_task : wp->w_task;
	what = wp->w_drv_sendrec != NULL ? "driver" :
	    wp->w_sendrec != NULL || wp->w_fs_task != NONE ? "file system" : "-";
	if (i + 1 < NR_WTHREADS) {
		struct worker_thread *np = &workers[i + 1];
		if ((np->w_fp != NULL ? np->w_fp->fp_endpoint : NONE) == proc &&
		    (np->w_fp != NULL ? np->w_m_in.m_type : 0) == call &&
		    (np->w_fs_task != NONE ? np->w_fs_task : np->w_task) ==
		    waits &&
		    (np->w_drv_sendrec != NULL) == (wp->w_drv_sendrec != NULL) &&
		    (np->w_sendrec != NULL) == (wp->w_sendrec != NULL) &&
		    (np->w_fs_task != NONE) == (wp->w_fs_task != NONE))
			continue;
	}
	if (first == i)
		printf("VFS: worker %d: ", i);
	else
		printf("VFS: workers %d-%d: ", first, i);
	printf("process %d, call 0x%x, waits for %d (%s)\n", proc, call,
	    waits, what);
	first = i + 1;
  }
}

/*===========================================================================*
 *				worker_borrow_proc			     *
 *===========================================================================*/
struct worker_thread *worker_borrow_proc(struct fproc *rfp)
{
/* Perform an incredibly ugly action that completely violates the threading
 * model: change the current working thread's process context to another
 * process. The caller holds the lock to both the calling and the target
 * process. This code is here *only* and *strictly* for the reboot code, and
 * *must not* be used for anything else.
 *
 * The target process can have a worker already, for example for the exit of a
 * process that PM killed just before the reboot. That worker has not started the
 * work: it does this only when it has the lock of the process. Return it, for
 * worker_return_proc(). In the meantime, the replies of drivers for the process
 * come to this thread.
 */
  struct worker_thread *worker;

  worker = rfp->fp_worker;
  rfp->fp_worker = self;
  self->w_fp = rfp;
  fp = rfp;
  return worker;
}

/*===========================================================================*
 *				worker_return_proc			     *
 *===========================================================================*/
void worker_return_proc(struct fproc *org_fp, struct worker_thread *worker)
{
/* End the use of the process of worker_borrow_proc(), which returned 'worker',
 * and change back to process 'org_fp'.
 */
  struct fproc *rfp = fp;

  rfp->fp_worker = worker;
  self->w_fp = org_fp;
  fp = org_fp;

  if (rfp == org_fp || worker != NULL)
	return;

  /* Work that came in the meantime has no worker: worker_start() left it to
   * this thread.
   */
  if (rfp->fp_func != NULL || (rfp->fp_flags & (FP_PM_WORK | FP_SDEV_REPLY)))
	worker_try_activate(rfp, rfp->fp_flags & FP_SRV_PROC);
}
