/*
 * a loop that gets messages requesting work, carries out the work, and sends
 * replies.
 *
 * The entry points into this file are:
 *   main:	main program of the Virtual File System
 *   reply:	send a reply to a process after the requested work is done
 *
 */

#include "fs.h"
#include <fcntl.h>
#include <string.h>
#include <stdio.h>
#include <signal.h>
#include <assert.h>
#include <stdlib.h>
#include <sys/ioc_memory.h>
#include <sys/svrctl.h>
#include <sys/select.h>
#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/const.h>
#include <minix/endpoint.h>
#include <minix/safecopies.h>
#include <minix/debug.h>
#include <minix/vfsif.h>
#include "file.h"
#include "vmnt.h"
#include "vnode.h"

#if ENABLE_SYSCALL_STATS
EXTERN unsigned long calls_stats[NR_VFS_CALLS];
#endif

/* Thread related prototypes */
static void do_reply(struct worker_thread *wp);
static void do_init_root(void);
static void handle_work(void (*func)(void));

static int get_work(void);
static int accept_message(void);
static void dispatch(void);
static void service_pm(void);
static int unblock(struct fproc *rfp);

/* SEF functions and variables. */
static void sef_local_startup(void);

static int sef_cb_init_fresh(int type, sef_init_info_t *info);
static int sef_cb_init_lu(int type, sef_init_info_t *info);

/*===========================================================================*
 *				main					     *
 *===========================================================================*/
int main(void)
{
/* This is the main program of the file system.  The main loop consists of
 * three major activities: getting new work, processing the work, and sending
 * the reply.  This loop never terminates as long as the file system runs.
 */
  /* SEF local startup. */
  sef_local_startup();

  printf("Started VFS: %d worker thread(s)\n", NR_WTHREADS);

#ifdef VFS_KERNEL_THREADS
  /* Idle workers receive requests: the work runs with the priority of the
   * caller, on the CPU of the caller.
   */
  worker_pool();
#endif

  /* This is the main loop that gets work, processes it, and sends replies. */
  while (TRUE) {
#ifdef VFS_KERNEL_THREADS
	self = NULL;
#else
	worker_yield();	/* let other threads run */
#endif

	send_work();

	/* The get_work() function returns TRUE if we have a new message to
	 * process. It returns FALSE if it spawned other thread activities.
	 */
	if (!get_work())
		continue;

	dispatch();
  }
  return(OK);				/* shouldn't come here */
}

/*===========================================================================*
 *				dispatch				     *
 *===========================================================================*/
static void dispatch(void)
{
/* Handle the message in m_in, from the process of 'fp'. The main thread
 * calls this function, and so does a worker that received the message in
 * its wait for work (worker_dispatch()).
 */
  int transid;
  struct worker_thread *wp;

  transid = TRNS_GET_ID(m_in.m_type);
  if (IS_VFS_FS_TRANSID(transid)) {
	wp = worker_get((thread_t) transid - VFS_TRANSID);
	if (wp == NULL || wp->w_fp == NULL) {
		printf("VFS: spurious message %d from endpoint %d\n",
			m_in.m_type, m_in.m_source);
		return;
	}
	m_in.m_type = TRNS_DEL_ID(m_in.m_type);
	do_reply(wp);
	return;
  } else if (who_e == PM_PROC_NR) { /* Calls from PM */
	/* Special control messages from PM */
	service_pm();
	return;
  } else if (is_notify(call_nr)) {
	/* A task ipc_notify()ed us */
	switch (who_e) {
	case DS_PROC_NR:
		/* Start a thread to handle DS events, if no thread
		 * is pending or active for it already. DS is not
		 * supposed to issue calls to VFS or be the subject of
		 * postponed PM requests, so this should be no problem.
		 */
		if (worker_can_start(fp))
			handle_work(ds_event);
		break;
	case KERNEL:
		worker_dump();
		break;
	case CLOCK:
		/* Timer expired. Used only for select(). Check it. */
		expire_timers(m_in.m_notify.timestamp);
		break;
	default:
		printf("VFS: ignoring notification from %d\n", who_e);
	}
	return;
  } else if (who_p < 0) { /* i.e., message comes from a task */
	/* We're going to ignore this message. Tasks should
	 * send ipc_notify()s only.
	 */
	 printf("VFS: ignoring message from %d (%d)\n", who_e, call_nr);
	 return;
  }

  if (IS_BDEV_RS(call_nr)) {
	/* We've got results for a block device request. */
	bdev_reply();
  } else if (IS_CDEV_RS(call_nr)) {
	/* We've got results for a character device request. */
	cdev_reply();
  } else if (IS_SDEV_RS(call_nr)) {
	/* We've got results for a socket driver request. */
	sdev_reply();
  } else {
	/* Normal syscall. This spawns a new thread. */
	handle_work(do_work);
  }
}

/*===========================================================================*
 *				worker_dispatch				     *
 *===========================================================================*/
void worker_dispatch(message *m_ptr, int status)
{
/* An idle worker received the message in 'm_ptr' (cond_wait_pool()). Handle
 * it as the main thread does. The caller sets 'self' to NULL.
 */
  assert(self == NULL);
  if (sef_handle_message(m_ptr, status))
	return;
  m_in = *m_ptr;
  if (accept_message())
	dispatch();
}

/*===========================================================================*
 *				worker_main_work			     *
 *===========================================================================*/
void worker_main_work(void)
{
/* Do the work that the main thread does before it receives: send the
 * requests that wait for a file system, and revive a suspended process. A
 * worker calls this function before it waits for work, because the main
 * thread can wait in its receive for a long time. The caller sets 'self' to
 * NULL; the work for a revived process can come to the caller.
 */
  struct fproc *rp;

  send_work();
  if (reviving == 0)
	return;
  for (rp = &fproc[0]; rp < &fproc[NR_PROCS]; rp++) {
	if (rp->fp_pid != PID_FREE && (rp->fp_flags & FP_REVIVED)) {
		if (unblock(rp))
			dispatch();
		return;
	}
  }
  panic("VFS: worker_main_work couldn't revive anyone");
}

/*===========================================================================*
 *			       handle_work				     *
 *===========================================================================*/
static void handle_work(void (*func)(void))
{
/* Handle asynchronous device replies and new system calls. If the originating
 * endpoint is an FS endpoint, take extra care not to get in deadlock. */
  endpoint_t proc_e;
  int is_srv = FALSE;

  proc_e = m_in.m_source;

  if (fp->fp_flags & FP_SRV_PROC) {
	if (find_fs(proc_e) != NULL) {
		/* A callback from an FS endpoint. Can do only one at once. */
		if (vmnt_in_callback(proc_e)) {
			replycode(proc_e, EAGAIN);
			return;
		}
		/* Already trying to resolve a deadlock? Can't handle more. */
		if (worker_available() == 0) {
			replycode(proc_e, EAGAIN);
			return;
		}
		/* A thread is available. Set callback flag. */
		vmnt_set_callback(proc_e, TRUE);
	}

	/* The request may use the worker threads for services. */
	is_srv = TRUE;
  }

  worker_start(fp, func, &m_in, is_srv);
}


/*===========================================================================*
 *			       do_reply				             *
 *===========================================================================*/
static void do_reply(struct worker_thread *wp)
{
  if (wp->w_task != who_e) {
	printf("VFS: tid %d: expected %d to reply, not %d\n",
		wp->w_tid, wp->w_task, who_e);
	return;
  }
  /* It should be impossible to trigger the following case, but it is here for
   * consistency reasons: worker_stop() resets w_sendrec but not w_task.
   */
  if (wp->w_sendrec == NULL) {
	printf("VFS: tid %d: late reply from %d ignored\n", wp->w_tid, who_e);
	return;
  }
  *wp->w_sendrec = m_in;
  wp->w_sendrec = NULL;
  wp->w_task = NONE;
  if (wp->w_vmnt != NULL)	/* We've got our reply, make room for others */
	wp->w_vmnt->m_comm.c_cur_reqs--;
  worker_signal(wp); /* Continue this thread */
}

/*===========================================================================*
 *			       do_pending_pipe				     *
 *===========================================================================*/
static void do_pending_pipe(void)
{
  vir_bytes buf;
  size_t nbytes, cum_io;
  int r, op, fd;
  struct filp *f;
  tll_access_t locktype;

  assert(fp->fp_blocked_on == FP_BLOCKED_ON_NONE);

  /*
   * We take all our needed resumption state from the m_in message, which is
   * filled by unblock().  Since this is an internal resumption, there is no
   * need to perform extensive checks on the message fields.
   */
  fd = job_m_in.m_lc_vfs_readwrite.fd;
  buf = job_m_in.m_lc_vfs_readwrite.buf;
  nbytes = job_m_in.m_lc_vfs_readwrite.len;
  cum_io = job_m_in.m_lc_vfs_readwrite.cum_io;

  /* A different thread of the process can close the descriptor after the
   * revive and before this worker runs (pipe_fd_close() ends the calls that
   * still wait). Then the call ends as a call on a closed descriptor.
   */
  f = fdt_filp(fp->fp_fdt, fd);
  if (f == NULL || f->filp_mode == FILP_CLOSED ||
      !S_ISFIFO(f->filp_vno->v_mode)) {
	replycode(fp->fp_endpoint, cum_io > 0 ? (int)cum_io : EBADF);
	return;
  }

  locktype = (job_call_nr == VFS_READ) ? VNODE_READ : VNODE_WRITE;
  op = (job_call_nr == VFS_READ) ? READING : WRITING;
  lock_filp(f, locktype);

  r = rw_pipe(op, who_e, f, job_call_nr, fd, buf, nbytes, cum_io);

  if (r != SUSPEND) { /* Do we have results to report? */
	/* Process is writing, but there is no reader. Send a SIGPIPE signal.
	 * This should match the corresponding code in read_write().
	 */
	if (r == EPIPE && op == WRITING) {
		if (!(f->filp_flags & O_NOSIGPIPE))
			sys_kill(fp->fp_endpoint, SIGPIPE);
	}

	replycode(fp->fp_endpoint, r);
  }

  unlock_filp(f);
}

/*===========================================================================*
 *			       do_work					     *
 *===========================================================================*/
void do_work(void)
{
  unsigned int call_index;
  int error;

  if (fp->fp_pid == PID_FREE) {
	/* Process vanished before we were able to handle request.
	 * Replying has no use. Just drop it.
	 */
	return;
  }

  memset(&job_m_out, 0, sizeof(job_m_out));

  /* After a reboot closed its files, a service has no root directory and no
   * working directory: a call with a path cannot work. VM can still make its
   * calls, which do not use directories: other services can wait for VM.
   */
  if ((fp->fp_flags & FP_REBOOT) && job_call_nr != VFS_VMCALL) {
	reply(&job_m_out, fp->fp_endpoint, EIO);
	return;
  }

  /* At this point we assume that we're dealing with a call that has been
   * made specifically to VFS. Typically it will be a POSIX call from a
   * normal process, but we also handle a few calls made by drivers such
   * such as UDS and VND through here. Call the internal function that
   * does the work.
   */
  if (IS_VFS_CALL(job_call_nr)) {
	call_index = (unsigned int) (job_call_nr - VFS_BASE);

	if (call_index < NR_VFS_CALLS && call_vec[call_index] != NULL) {
#if ENABLE_SYSCALL_STATS
		calls_stats[call_index]++;
#endif
		/* The threads of a process share a file descriptor
		 * table. Do one call at a time on the table, so that two
		 * threads cannot get the same new file descriptor.
		 */
		lock_fdtable(fp);
		proc_dirs_sync(fp);
		error = (*call_vec[call_index])();
		unlock_fdtable(fp);
	} else
		error = ENOSYS;
  } else
	error = ENOSYS;

  /* Copy the results back to the user and send reply. */
  if (error != SUSPEND) reply(&job_m_out, fp->fp_endpoint, error);
}

/*===========================================================================*
 *				sef_cb_lu_prepare			     *
 *===========================================================================*/
static int sef_cb_lu_prepare(int state)
{
/* This function is called to decide whether we can enter the given live
 * update state, and to prepare for such an update. If we are requested to
 * update to a request-free or protocol-free state, make sure there is no work
 * pending or being processed, and shut down all worker threads.
 */

  switch (state) {
  case SEF_LU_STATE_REQUEST_FREE:
  case SEF_LU_STATE_PROTOCOL_FREE:
	if (!worker_idle()) {
		printf("VFS: worker threads not idle, blocking update\n");
		break;
	}

	worker_cleanup();

	return OK;
  }

  return ENOTREADY;
}

/*===========================================================================*
 *			       sef_cb_lu_state_changed			     *
 *===========================================================================*/
static void sef_cb_lu_state_changed(int old_state, int state)
{
/* Worker threads (especially their stacks) pose a serious problem for state
 * transfer during live update, and therefore, we shut down all worker threads
 * during live update and restart them afterwards. This function is called in
 * the old VFS instance when the state changed. We use it to restart worker
 * threads after a failed live update.
 */

  if (state != SEF_LU_STATE_NULL)
	return;

  switch (old_state) {
  case SEF_LU_STATE_REQUEST_FREE:
  case SEF_LU_STATE_PROTOCOL_FREE:
	worker_init();
  }
}

/*===========================================================================*
 *				sef_cb_init_lu				     *
 *===========================================================================*/
static int sef_cb_init_lu(int type, sef_init_info_t *info)
{
/* This function is called in the new VFS instance during a live update. */
  int r;

  /* Perform regular state transfer. */
  if ((r = SEF_CB_INIT_LU_DEFAULT(type, info)) != OK)
	return r;

  /* Recreate worker threads, if necessary. */
  switch (info->prepare_state) {
  case SEF_LU_STATE_REQUEST_FREE:
  case SEF_LU_STATE_PROTOCOL_FREE:
	worker_init();
  }

  return OK;
}

/*===========================================================================*
 *			       sef_local_startup			     *
 *===========================================================================*/
static void sef_local_startup(void)
{
  /* Register init callbacks. */
  sef_setcb_init_fresh(sef_cb_init_fresh);
  sef_setcb_handled(thread_msg_handled);
  sef_setcb_init_restart(SEF_CB_INIT_RESTART_STATEFUL);

  /* Register live update callbacks. */
  sef_setcb_init_lu(sef_cb_init_lu);
  sef_setcb_lu_prepare(sef_cb_lu_prepare);
  sef_setcb_lu_state_changed(sef_cb_lu_state_changed);
  sef_setcb_lu_state_isvalid(sef_cb_lu_state_isvalid_standard);

  /* Let SEF perform startup. */
  sef_startup();
}

/*===========================================================================*
 *				sef_cb_init_fresh			     *
 *===========================================================================*/
static int sef_cb_init_fresh(int UNUSED(type), sef_init_info_t *info)
{
/* Initialize the virtual file server. */
  int s, i;
  struct fproc *rfp;
  message mess;
  struct rprocpub rprocpub[NR_BOOT_PROCS];

  self = NULL;
  verbose = 0;

  /* Initialize proc endpoints to NONE */
  for (rfp = &fproc[0]; rfp < &fproc[NR_PROCS]; rfp++) {
	rfp->fp_endpoint = NONE;
	rfp->fp_pid = PID_FREE;
	rfp->fp_fdt = &fdtable[rfp - fproc];
	fdt_init(rfp->fp_fdt, rfp - fproc);
  }

  /* Initialize the process table with help of the process manager messages.
   * Expect one message for each system process with its slot number and pid.
   * When no more processes follow, the magic process number NONE is sent.
   * Then, stop and synchronize with the PM.
   */
  do {
	if ((s = sef_receive(PM_PROC_NR, &mess)) != OK)
		panic("VFS: couldn't receive from PM: %d", s);

	if (mess.m_type != VFS_PM_INIT)
		panic("unexpected message from PM: %d", mess.m_type);

	if (NONE == mess.VFS_PM_ENDPT) break;

	rfp = &fproc[mess.VFS_PM_SLOT];
	rfp->fp_flags = FP_NOFLAGS;
	rfp->fp_pid = mess.VFS_PM_PID;
	rfp->fp_endpoint = mess.VFS_PM_ENDPT;
	rfp->fp_blocked_on = FP_BLOCKED_ON_NONE;
	rfp->fp_realuid = (uid_t) SYS_UID;
	rfp->fp_effuid = (uid_t) SYS_UID;
	rfp->fp_realgid = (gid_t) SYS_GID;
	rfp->fp_effgid = (gid_t) SYS_GID;
	rfp->fp_umask = ~0;
  } while (TRUE);			/* continue until process NONE */
  mess.m_type = OK;			/* tell PM that we succeeded */
  s = ipc_send(PM_PROC_NR, &mess);		/* send synchronization message */

  system_hz = sys_hz();

  /* Subscribe to block and character driver events. */
  s = ds_subscribe("drv\\.[bc]..\\..*", DSF_INITIAL | DSF_OVERWRITE);
  if (s != OK) panic("VFS: can't subscribe to driver events (%d)", s);

  /* Initialize worker threads */
  /* The main thread holds the VFS lock (threads.c). */
  thread_init_main();
  worker_init();

  /* Initialize global locks */
  if (mutex_init(&bsf_lock, NULL) != 0)
	panic("VFS: couldn't initialize block special file lock");

  init_dmap();			/* Initialize device table. */
  init_smap();			/* Initialize socket table. */

  /* Map all the services in the boot image. */
  if ((s = sys_safecopyfrom(RS_PROC_NR, info->rproctab_gid, 0,
			    (vir_bytes) rprocpub, sizeof(rprocpub))) != OK){
	panic("sys_safecopyfrom failed: %d", s);
  }
  for (i = 0; i < NR_BOOT_PROCS; i++) {
	if (rprocpub[i].in_use) {
		if ((s = map_service(&rprocpub[i])) != OK) {
			panic("VFS: unable to map service: %d", s);
		}
	}
  }

  /* Initialize locks and initial values for all processes. */
  for (rfp = &fproc[0]; rfp < &fproc[NR_PROCS]; rfp++) {
	if (mutex_init(&rfp->fp_lock, NULL) != 0)
		panic("unable to initialize fproc lock");
	if (mutex_init(&fdtable[rfp - fproc].fd_lock, NULL) != 0)
		panic("unable to initialize file descriptor table lock");
	rfp->fp_worker = NULL;
#if LOCK_DEBUG
	rfp->fp_vp_rdlocks = 0;
	rfp->fp_vmnt_rdlocks = 0;
#endif

	/* Initialize process directories. mount_fs will set them to the
	 * correct values.
	 */
	rfp->fp_rd = NULL;
	rfp->fp_wd = NULL;
  }

  init_vnodes();		/* init vnodes */
  init_locks();		/* init fcntl(2) locks */
  init_cache();			/* init the name and attribute caches */
  init_vmnts();			/* init vmnt structures */
  init_kqueue();		/* init kqueue() structures */
  init_inotify();	/* init inotify(7) structures */
  init_select();		/* init select() structures; after init_kqueue() */
  init_filps();			/* Init filp structures */
  cpf_prealloc(NR_GRANTS);	/* No growth of the grant table in a call */

  /* Mount PFS and initial file system root. */
  worker_start(fproc_addr(VFS_PROC_NR), do_init_root, &mess /*unused*/,
	FALSE /*is_srv*/);

  /* Disallow requests from e.g. init(8) while doing the initial mounting. The
   * main thread does this, while it has the VFS lock: another worker can
   * receive a request before the worker of do_init_root() runs.
   */
  worker_allow(FALSE);

  return(OK);
}

/*===========================================================================*
 *			       do_init_root				     *
 *===========================================================================*/
static void do_init_root(void)
{
/* Mount PFS and the root file system. The requests wait in the meantime. */
  char *mount_type, *mount_label;
  int r;

  /* Mount the pipe file server. */
  mount_pfs();

  /* Mount the root file system. */
  mount_type = "mfs";       /* FIXME: use boot image process name instead */
  mount_label = "fs_imgrd"; /* FIXME: obtain this from RS */

  r = mount_fs(DEV_IMGRD, "bootramdisk", "/", MFS_PROC_NR, 0, 0,
	mount_type, mount_label);
  if (r != OK)
	panic("Failed to initialize root");

  /* All done with mounting, allow requests now. */
  worker_allow(TRUE);
}

/*===========================================================================*
 *				lock_proc				     *
 *===========================================================================*/
void lock_proc(struct fproc *rfp)
{
  int r;
  struct worker_thread *org_self;

  r = mutex_trylock(&rfp->fp_lock);
  if (r == 0) return;

  org_self = worker_suspend();

  if ((r = mutex_lock(&rfp->fp_lock)) != 0)
	panic("unable to lock fproc lock: %d", r);

  worker_resume(org_self);
}

/*===========================================================================*
 *				lock_fdtable				     *
 *===========================================================================*/
void lock_fdtable(struct fproc *rfp)
{
  int r;
  struct worker_thread *org_self;

  r = mutex_trylock(&rfp->fp_fdt->fd_lock);
  if (r == 0) return;

  org_self = worker_suspend();

  if ((r = mutex_lock(&rfp->fp_fdt->fd_lock)) != 0)
	panic("unable to lock file descriptor table: %d", r);

  worker_resume(org_self);
}

/*===========================================================================*
 *				unlock_fdtable				     *
 *===========================================================================*/
void unlock_fdtable(struct fproc *rfp)
{
  int r;

  if ((r = mutex_unlock(&rfp->fp_fdt->fd_lock)) != 0)
	panic("unable to unlock file descriptor table: %d", r);
}

/*===========================================================================*
 *				unlock_proc				     *
 *===========================================================================*/
void unlock_proc(struct fproc *rfp)
{
  int r;

  if ((r = mutex_unlock(&rfp->fp_lock)) != 0)
	panic("Failed to unlock: %d", r);
}

/*===========================================================================*
 *				thread_cleanup				     *
 *===========================================================================*/
void thread_cleanup(void)
{
/* Perform cleanup actions for a worker thread. */

#if LOCK_DEBUG
  check_filp_locks_by_me();
  check_vnode_locks_by_me(fp);
  check_vmnt_locks_by_me(fp);
#endif

  if (fp->fp_flags & FP_SRV_PROC) {
	if (find_fs(fp->fp_endpoint) != NULL)
		vmnt_set_callback(fp->fp_endpoint, FALSE);
  }
}

/*===========================================================================*
 *				get_work				     *
 *===========================================================================*/
static int get_work(void)
{
  /* Normally wait for new input.  However, if 'reviving' is nonzero, a
   * suspended process must be awakened.  Return TRUE if there is a message to
   * process (usually newly received, but possibly a resumed request), or FALSE
   * if a thread for other activities has been spawned instead.
   */
  message in, out;
  struct reply_slot *rs;
  endpoint_t dest;
  int r, out_r, status = 0;
  register struct fproc *rp;

  if (reviving != 0) {
	/* Find a suspended process. */
	for (rp = &fproc[0]; rp < &fproc[NR_PROCS]; rp++)
		if (rp->fp_pid != PID_FREE && (rp->fp_flags & FP_REVIVED))
			return unblock(rp); /* So main loop can process job */

	panic("VFS: get_work couldn't revive anyone");
  }

  for(;;) {
	/* Normal case.  No one to revive. Get a useful request. The kernel
	 * call also sends the reply that waits. The workers can run while the
	 * main thread receives, thus it uses its own copies of the messages.
	 */
	rs = thread_reply_slot();
	dest = rs->rs_dest;
	out = rs->rs_msg;
	rs->rs_dest = NONE;
	thread_release();
	r = sef_reply_receive_status(dest, &out, &out_r, ANY, &in, &status);
	thread_acquire(status);
	if (r != OK)
		panic("VFS: sef_receive error: %d", r);
	if (dest != NONE && out_r != OK) {
		printf("VFS: couldn't send reply %d to %d: %d\n", out.m_type,
			dest, out_r);
		util_stacktrace();
	}
	m_in = in;
	if (accept_message())
		return TRUE;
  }
  /* NOTREACHED */
}

/*===========================================================================*
 *				accept_message				     *
 *===========================================================================*/
static int accept_message(void)
{
/* Set 'fp' for the message in m_in. Return FALSE if VFS must ignore the
 * message.
 */
  int proc_p;

  {
	proc_p = _ENDPOINT_P(m_in.m_source);
	if (proc_p < 0 || proc_p >= NR_PROCS) fp = NULL;
	else fp = &fproc[proc_p];

	/* Negative who_p is never used to access the fproc array. Negative
	 * numbers (kernel tasks) are treated in a special way.
	 */
	if (fp && fp->fp_endpoint == NONE) {
		printf("VFS: ignoring request from %d: NONE endpoint %d (%d)\n",
			m_in.m_source, who_p, m_in.m_type);
		return FALSE;
	}

	/* Internal consistency check; our mental image of process numbers and
	 * endpoints must match with how the rest of the system thinks of them.
	 */
	if (fp && fp->fp_endpoint != who_e) {
		if (fproc[who_p].fp_endpoint == NONE)
			printf("slot unknown even\n");

		panic("VFS: receive endpoint inconsistent (source %d, who_p "
			"%d, stored ep %d, who_e %d).\n", m_in.m_source, who_p,
			fproc[who_p].fp_endpoint, who_e);
	}

	return TRUE;
  }
}

/*===========================================================================*
 *				reply_failed				     *
 *===========================================================================*/
void reply_failed(struct reply_slot *rs, int r)
{
/* Report the error of the send of the reply in 'rs'. */
  if (r != OK) {
	printf("VFS: %d couldn't send reply %d to %d: %d\n", thread_id(),
		rs->rs_msg.m_type, rs->rs_dest, r);
	util_stacktrace();
  }
}

/*===========================================================================*
 *				flush_reply				     *
 *===========================================================================*/
void flush_reply(void)
{
/* Send the reply that waits for the current thread, if there is one. */
  struct reply_slot *rs = thread_reply_slot();

  if (rs->rs_dest != NONE) {
	reply_failed(rs, ipc_sendnb(rs->rs_dest, &rs->rs_msg));
	rs->rs_dest = NONE;
  }
}

/*===========================================================================*
 *				reply					     *
 *===========================================================================*/
void reply(message *m_out, endpoint_t whom, int result)
{
/* Send a reply to a user process.  If the send fails, just ignore it.
 *
 * The reply waits until the thread waits: the main thread sends it with
 * its next receive in one kernel call (REPLYREC), a worker before it waits
 * (threads.c). Each thread has one reply that waits.
 */
  struct reply_slot *rs = thread_reply_slot();

  flush_reply();
  m_out->m_type = result;
  rs->rs_msg = *m_out;
  rs->rs_dest = whom;
}

/*===========================================================================*
 *				replycode				     *
 *===========================================================================*/
void replycode(endpoint_t whom, int result)
{
/* Send a reply to a user process.  If the send fails, just ignore it. */
  message m_out;

  memset(&m_out, 0, sizeof(m_out));

  reply(&m_out, whom, result);
}

/*===========================================================================*
 *				is_controlling_process			     *
 *===========================================================================*/
static int is_controlling_process(const struct fproc *rfp)
{
/* A session leader with a controlling terminal is the controlling process of
 * that terminal. When it exits, PM sends SIGHUP to its process group. A
 * session leader without a terminal (a daemon after setsid()) causes no
 * signal.
 */
  return (rfp->fp_flags & FP_SESLDR) && rfp->fp_tty != 0;
}

/*===========================================================================*
 *				service_pm_postponed			     *
 *===========================================================================*/
void service_pm_postponed(void)
{
  int r, term_signal, ctty, wstatus = 0;
  pid_t exit_pid = 0;
  vir_bytes core_path;
  vir_bytes exec_path, stack_frame, pc, newsp, ps_str;
  size_t exec_path_len, stack_frame_len;
  endpoint_t proc_e;
  message m_out;

  memset(&m_out, 0, sizeof(m_out));

  switch(job_call_nr) {
  case VFS_PM_EXEC:
	proc_e = job_m_in.m_pm_vfs_exec.endpt;
	exec_path = job_m_in.m_pm_vfs_exec.path;
	exec_path_len = (size_t) job_m_in.m_pm_vfs_exec.path_len;
	stack_frame = job_m_in.m_pm_vfs_exec.frame;
	stack_frame_len = (size_t) job_m_in.m_pm_vfs_exec.frame_len;
	ps_str = job_m_in.m_pm_vfs_exec.ps_str;

	assert(proc_e == fp->fp_endpoint);

	pc = newsp = 0;
	r = pm_exec(exec_path, exec_path_len, stack_frame, stack_frame_len,
		job_m_in.m_pm_vfs_exec.flags, &pc, &newsp, &ps_str);
	if (r == OK && !(job_m_in.m_pm_vfs_exec.flags & VFS_EXEC_CHECK))
		kqueue_proc_exec(fp->fp_pid);

	/* Reply status to PM */
	m_out.m_type = VFS_PM_EXEC_REPLY;
	m_out.m_vfs_pm_exec_reply.endpt = proc_e;
	m_out.m_vfs_pm_exec_reply.status = r;
	m_out.m_vfs_pm_exec_reply.pc = pc;
	m_out.m_vfs_pm_exec_reply.newsp = newsp;
	m_out.m_vfs_pm_exec_reply.ps_str = ps_str;

	break;

  case VFS_PM_EXIT:
	proc_e = job_m_in.VFS_PM_ENDPT;

	assert(proc_e == fp->fp_endpoint);

	if (!(fp->fp_flags & FP_THREAD))
		exit_pid = fp->fp_pid;
	wstatus = job_m_in.VFS_PM_WSTATUS;
	ctty = is_controlling_process(fp);
	pm_exit();

	m_out.m_type = VFS_PM_EXIT_REPLY;
	m_out.VFS_PM_ENDPT = proc_e;
	m_out.VFS_PM_CTTY = ctty;

	break;

  case VFS_PM_DUMPCORE:
	proc_e = job_m_in.VFS_PM_ENDPT;
	term_signal = job_m_in.VFS_PM_TERM_SIG;
	core_path = (vir_bytes) job_m_in.VFS_PM_PATH;

	/* A zero signal used to indicate that a coredump should be generated
	 * without terminating the target process, but this was broken in so
	 * many ways that we no longer support this. Userland should implement
	 * this functionality itself, for example through ptrace(2).
	 */
	if (term_signal == 0)
		panic("no termination signal given for coredump!");

	assert(proc_e == fp->fp_endpoint);

	if (!(fp->fp_flags & FP_THREAD))
		exit_pid = fp->fp_pid;
	wstatus = job_m_in.VFS_PM_WSTATUS;
	ctty = is_controlling_process(fp);
	r = pm_dumpcore(term_signal, core_path);

	/* Reply status to PM */
	m_out.m_type = VFS_PM_CORE_REPLY;
	m_out.VFS_PM_ENDPT = proc_e;
	m_out.VFS_PM_STATUS = r;
	m_out.VFS_PM_CTTY = ctty;

	break;

  case VFS_PM_UNPAUSE:
	proc_e = job_m_in.VFS_PM_ENDPT;

	assert(proc_e == fp->fp_endpoint);

	/* A caught signal interrupts a call. Record it for pselect(2). */
	fp->fp_sigcount = job_m_in.VFS_PM_SIGCOUNT;
	unpause(job_m_in.VFS_PM_RESTART);

	m_out.m_type = VFS_PM_UNPAUSE_REPLY;
	m_out.VFS_PM_ENDPT = proc_e;

	break;

  default:
	panic("Unhandled postponed PM call %d", job_m_in.m_type);
  }

  flush_reply();
  r = ipc_send(PM_PROC_NR, &m_out);
  if (r != OK)
	panic("service_pm_postponed: ipc_send failed: %d", r);

  /* Report an exit to the kqueues after PM has the reply: PM makes the process
   * a zombie then, so that wait(2) finds it when the event comes.
   */
  if (exit_pid != 0)
	kqueue_proc_exit(exit_pid, wstatus);
}

/*===========================================================================*
 *				service_pm				     *
 *===========================================================================*/
static void service_pm(void)
{
/* Process a request from PM. This function is called from the main thread, and
 * may therefore not block. Any requests that may require blocking the calling
 * thread must be executed in a separate thread. Aside from VFS_PM_REBOOT, all
 * requests from PM involve another, target process: for example, PM tells VFS
 * that a process is performing a setuid() call. For some requests however,
 * that other process may not be idle, and in that case VFS must serialize the
 * PM request handling with any operation is it handling for that target
 * process. As it happens, the requests that may require blocking are also the
 * ones where the target process may not be idle. For both these reasons, such
 * requests are run in worker threads associated to the target process.
 */
  struct fproc *rfp;
  int r, slot;
  message m_out;

  memset(&m_out, 0, sizeof(m_out));

  switch (call_nr) {
  case VFS_PM_SETUID:
	{
		endpoint_t proc_e;
		uid_t euid, ruid;

		proc_e = m_in.VFS_PM_ENDPT;
		euid = m_in.VFS_PM_EID;
		ruid = m_in.VFS_PM_RID;

		pm_setuid(proc_e, euid, ruid);

		m_out.m_type = VFS_PM_SETUID_REPLY;
		m_out.VFS_PM_ENDPT = proc_e;
	}
	break;

  case VFS_PM_SETGID:
	{
		endpoint_t proc_e;
		gid_t egid, rgid;

		proc_e = m_in.VFS_PM_ENDPT;
		egid = m_in.VFS_PM_EID;
		rgid = m_in.VFS_PM_RID;

		pm_setgid(proc_e, egid, rgid);

		m_out.m_type = VFS_PM_SETGID_REPLY;
		m_out.VFS_PM_ENDPT = proc_e;
	}
	break;

  case VFS_PM_SETSID:
	{
		endpoint_t proc_e;

		proc_e = m_in.VFS_PM_ENDPT;
		pm_setsid(proc_e);

		m_out.m_type = VFS_PM_SETSID_REPLY;
		m_out.VFS_PM_ENDPT = proc_e;
	}
	break;

  case VFS_PM_EXEC:
  case VFS_PM_EXIT:
  case VFS_PM_DUMPCORE:
  case VFS_PM_UNPAUSE:
	{
		endpoint_t proc_e = m_in.VFS_PM_ENDPT;

		if(isokendpt(proc_e, &slot) != OK) {
			printf("VFS: proc ep %d not ok\n", proc_e);
			return;
		}

		rfp = &fproc[slot];

		/* PM requests on behalf of a proc are handled after the
		 * system call that might be in progress for that proc has
		 * finished. If the proc is not busy, we start a new thread.
		 */
		worker_start(rfp, NULL, &m_in, FALSE /*is_srv*/);

		return;
	}
  case VFS_PM_FORK:
  case VFS_PM_SRV_FORK:
	{
		endpoint_t pproc_e, proc_e;
		pid_t child_pid;
		uid_t reuid;
		gid_t regid;

		pproc_e = m_in.VFS_PM_PENDPT;
		proc_e = m_in.VFS_PM_ENDPT;
		child_pid = m_in.VFS_PM_CPID;
		reuid = m_in.VFS_PM_REUID;
		regid = m_in.VFS_PM_REGID;

		pm_fork(pproc_e, proc_e, child_pid);
		m_out.m_type = VFS_PM_FORK_REPLY;

		if (call_nr == VFS_PM_SRV_FORK) {
			m_out.m_type = VFS_PM_SRV_FORK_REPLY;
			pm_setuid(proc_e, reuid, reuid);
			pm_setgid(proc_e, regid, regid);
		}

		m_out.VFS_PM_ENDPT = proc_e;
	}
	break;
  case VFS_PM_THREAD:
	pm_thread(m_in.VFS_PM_PENDPT, m_in.VFS_PM_ENDPT, m_in.VFS_PM_CPID);
	m_out.m_type = VFS_PM_THREAD_REPLY;
	m_out.VFS_PM_ENDPT = m_in.VFS_PM_ENDPT;
	break;
  case VFS_PM_SETGROUPS:
	{
		endpoint_t proc_e;
		int group_no;
		gid_t *group_addr;

		proc_e = m_in.VFS_PM_ENDPT;
		group_no = m_in.VFS_PM_GROUP_NO;
		group_addr = (gid_t *) m_in.VFS_PM_GROUP_ADDR;

		pm_setgroups(proc_e, group_no, group_addr);

		m_out.m_type = VFS_PM_SETGROUPS_REPLY;
		m_out.VFS_PM_ENDPT = proc_e;
	}
	break;

  case VFS_PM_SIGNAL:
	/* A kqueue watches the signal. PM wants no reply. */
	kqueue_signal(m_in.VFS_PM_ENDPT, m_in.VFS_PM_SIGNO);
	return;

  case VFS_PM_REBOOT:
	/* Reboot requests are not considered postponed PM work and are instead
	 * handled from a separate worker thread that is associated with PM's
	 * process. PM makes no regular VFS calls, and thus, from VFS's
	 * perspective, PM is always idle. Therefore, we can safely do this.
	 * We do assume that PM sends us only one VFS_PM_REBOOT message at
	 * once, or ever for that matter. :)
	 */
	worker_start(fproc_addr(PM_PROC_NR), pm_reboot, &m_in,
		FALSE /*is_srv*/);

	return;

    default:
	printf("VFS: don't know how to handle PM request %d\n", call_nr);

	return;
  }

  flush_reply();
  r = ipc_send(PM_PROC_NR, &m_out);
  if (r != OK)
	panic("service_pm: ipc_send failed: %d", r);
}


/*===========================================================================*
 *				unblock					     *
 *===========================================================================*/
static int
unblock(struct fproc *rfp)
{
/* Unblock a process that was previously blocked on a pipe, a lock, a
 * kevent or the read of an inotify descriptor.  This is
 * done by reconstructing the original request and continuing/repeating it.
 * This function returns TRUE when it has restored a request for execution, and
 * FALSE if the caller should continue looking for work to do.
 */
  int blocked_on;

  blocked_on = rfp->fp_blocked_on;

  /* Reconstruct the original request from the saved data. */
  memset(&m_in, 0, sizeof(m_in));
  m_in.m_source = rfp->fp_endpoint;
  switch (blocked_on) {
  case FP_BLOCKED_ON_PIPE:
	assert(rfp->fp_pipe.callnr == VFS_READ ||
	    rfp->fp_pipe.callnr == VFS_WRITE);
	m_in.m_type = rfp->fp_pipe.callnr;
	m_in.m_lc_vfs_readwrite.fd = rfp->fp_pipe.fd;
	m_in.m_lc_vfs_readwrite.buf = rfp->fp_pipe.buf;
	m_in.m_lc_vfs_readwrite.len = rfp->fp_pipe.nbytes;
	m_in.m_lc_vfs_readwrite.cum_io = rfp->fp_pipe.cum_io;
	break;
  case FP_BLOCKED_ON_FLOCK:
	assert(rfp->fp_flock.cmd == F_SETLKW);
	m_in.m_type = VFS_FCNTL;
	m_in.m_lc_vfs_fcntl.fd = rfp->fp_flock.fd;
	m_in.m_lc_vfs_fcntl.cmd = rfp->fp_flock.cmd;
	m_in.m_lc_vfs_fcntl.arg_ptr = rfp->fp_flock.arg;
	break;
  case FP_BLOCKED_ON_INOTIFY:
	/* The read of an inotify descriptor runs again. */
	m_in.m_type = VFS_READ;
	m_in.m_lc_vfs_readwrite.fd = rfp->fp_inotify.fd;
	m_in.m_lc_vfs_readwrite.buf = rfp->fp_inotify.buf;
	m_in.m_lc_vfs_readwrite.len = rfp->fp_inotify.nbytes;
	break;
  case FP_BLOCKED_ON_KEVENT:
	/* The changes are done; do_kevent() takes the time-out from
	 * fp_kevent.
	 */
	m_in.m_type = VFS_KEVENT;
	m_in.m_lc_vfs_kevent.fd = rfp->fp_kevent.fd;
	m_in.m_lc_vfs_kevent.eventlist = rfp->fp_kevent.eventlist;
	m_in.m_lc_vfs_kevent.nevents = rfp->fp_kevent.nevents;
	rfp->fp_flags |= FP_KEVENT_RESUME;
	break;
  default:
	panic("unblocking call blocked on %d ??", blocked_on);
  }

  rfp->fp_blocked_on = FP_BLOCKED_ON_NONE;	/* no longer blocked */
  rfp->fp_flags &= ~FP_REVIVED;
  reviving--;
  assert(reviving >= 0);

  /* Pending pipe reads/writes cannot be repeated as is, and thus require a
   * special resumption procedure.
   */
  if (blocked_on == FP_BLOCKED_ON_PIPE) {
	worker_start(rfp, do_pending_pipe, &m_in, FALSE /*is_srv*/);
	return(FALSE);	/* Retrieve more work */
  }

  /* A lock, kevent or inotify read request. Repeat the original request as
   * though it just came in.
   */
  fp = rfp;
  return(TRUE);	/* We've unblocked a process */
}
