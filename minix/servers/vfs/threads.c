/*
 * The threads of VFS and their mutexes and condition variables (threads.h).
 *
 * On amd64, the workers are kernel threads that PM makes (PM_THREAD_CREATE).
 * VFS does not use libpthread: the start of libpthread calls PM, and PM waits
 * for VFS while the system starts. A thread waits with the park call of the
 * kernel and another thread ends the wait with the unpark call; an unpark
 * before the park ends the next park at once, thus a wake-up cannot get
 * lost.
 *
 * All threads use one lock, the VFS lock. A thread holds it while it runs
 * VFS code. A thread that releases the lock gives it to the thread that
 * waited the longest for it. Before the main thread receives, it waits until
 * all workers wait (thread_yield()), and it does not hold the lock while it
 * receives (thread_release(), thread_acquire()).
 *
 * An idle worker waits for work in cond_wait_pool(): it receives with
 * POOLRECV, thus the kernel gives it a request for VFS when it waits, with
 * the priority of the caller. A wake-up of the worker (cond_signal()) ends
 * the POOLRECV with an unpark.
 */
#include "fs.h"
#include <assert.h>
#include <time.h>

/* The rounds that a thread waits for the VFS lock on its CPU before it
 * parks. A park and an unpark cost more.
 */
#define LOCK_SPINS	2000

/* The slots of the threads that wait for the VFS lock: more than the
 * threads of VFS.
 */
#define LOCK_SLOTS	16

/* The rounds that a thread waits on its CPU for its turn to take a ticket
 * for a message (msg_turn()) before it parks. The thread with the earlier
 * message can be on the same CPU: then only a park lets it run.
 */
#define MSG_TURN_SPINS	2000

/* The time that a parked thread waits for its turn. Each delivery number
 * comes to a thread of VFS, thus the wait ends when the thread with the
 * earlier message takes its ticket. That thread can stop for a long time
 * when the CPU does not run it (for example a virtual CPU that the host
 * does not run): a short limit lets the later message go first, and VFS
 * then handles the messages of a driver in the wrong order. The limit is
 * a safety limit only: if a delivery number does not come, VFS writes a
 * message and continues.
 */
#define MSG_TURN_WAIT_S	1

/* The slots of the threads that wait for their turn: more than the threads
 * of VFS.
 */
#define MSG_SLOTS	16
#define MSG_SLOT_FREE	(IPC_STATUS_SEQ_MASK + 1)	/* no delivery number */

/* The stack of a worker. */
#define TH_STACKSIZE	(64 * 1024)

#ifdef VFS_KERNEL_THREADS

/* The VFS lock is a ticket lock: a thread takes the next ticket, and has
 * the lock when 'lock_serving' is its ticket. A thread that waits parks in
 * the slot of its ticket. No thread holds an inner lock, thus a thread that
 * the kernel does not run cannot stop the others (the kernel does not
 * preempt a thread of VFS for another thread of VFS with the same
 * priority).
 */
struct lock_slot {
  volatile unsigned ls_ticket;		/* the ticket of the thread */
  struct vthread *volatile ls_thread;	/* the thread that parks */
};
static volatile unsigned lock_next;	/* the next ticket */
static volatile unsigned lock_serving;	/* the ticket that has the lock */
static struct lock_slot lock_slots[LOCK_SLOTS];
__CTASSERT(LOCK_SLOTS > NR_WTHREADS + 1);	/* the workers and the main thread */

/* The threads of VFS receive on different CPUs. A thread that received a
 * message takes its ticket in the order of the delivery numbers of the
 * kernel (IPC_STATUS_SEQ()): thus VFS handles the messages of a driver in
 * the order in which the driver sent them. 'msg_seq' is the delivery number
 * of the next message.
 */
static volatile unsigned msg_seq;
static volatile int msg_seq_valid;	/* VFS has seen a delivery number */
static struct msg_slot {
  volatile unsigned ms_seq;		/* the delivery number of the thread */
  struct vthread *volatile ms_thread;	/* the thread that parks */
} msg_slots[MSG_SLOTS];
__CTASSERT(MSG_SLOTS > NR_WTHREADS + 1);

static struct vthread *cur;		/* the thread with the VFS lock */
static struct vthread main_vt;
static struct vwait idle_wait;		/* the main thread in thread_yield() */
static int running;			/* workers that do not wait */

static char stacks[NR_WTHREADS][TH_STACKSIZE] __aligned(16);
static int nr_stacks;

/*===========================================================================*
 *				lock_take, lock_give			     *
 *===========================================================================*/
static void park(void)
{
  int r;

  if ((r = _ipc_park(NONE, NULL)) != OK && r != EALREADY && r != EINTR)
	panic("VFS: park failed: %d", r);
}

static int msg_waits(unsigned seq)
{
/* Return TRUE if the message with delivery number 'seq' must wait for an
 * earlier message.
 */
  unsigned d = (seq - msg_seq) & IPC_STATUS_SEQ_MASK;

  return msg_seq_valid && d != 0 && d <= IPC_STATUS_SEQ_MASK / 2;
}

static void msg_turn(struct vthread *t, int status)
{
/* Wait until the messages that the kernel gave before the message with IPC
 * status 'status' have their tickets. Thread 't' received the message.
 */
  unsigned seq = IPC_STATUS_SEQ(status);
  struct msg_slot *ms;
  struct minix_park mp;
  int i, r = OK;

  for (i = 0; i < MSG_TURN_SPINS && msg_waits(seq); i++)
	__asm volatile("pause");
  if (!msg_waits(seq))
	return;

  /* Park in the slot. msg_done() changes 'msg_seq' and then reads the
   * slot; this thread writes the slot and then reads 'msg_seq': one of the
   * two sees the change of the other.
   */
  ms = &msg_slots[seq % MSG_SLOTS];
  ms->ms_thread = t;
  __sync_synchronize();
  ms->ms_seq = seq;
  __sync_synchronize();
  mp.mp_clock = CLOCK_MONOTONIC;
  mp.mp_flags = 0;
  mp.mp_sec = MSG_TURN_WAIT_S;
  mp.mp_nsec = 0;
  while (msg_waits(seq)) {
	r = _ipc_park(NONE, &mp);
	if (r == ETIMEDOUT && msg_waits(seq)) {
		printf("VFS: no message with delivery number %u in %d s; "
		    "message %u goes first\n", msg_seq, MSG_TURN_WAIT_S,
		    seq);
		break;
	}
	/* The turn can come just after the time-out. */
	if (r != OK && r != EALREADY && r != EINTR && r != ETIMEDOUT)
		panic("VFS: park failed: %d", r);
  }
  ms->ms_seq = MSG_SLOT_FREE;
}

static void msg_done(int status)
{
/* The message with IPC status 'status' has its ticket. Unpark the thread
 * with the next message, if it parks. An unpark can come to a thread that
 * does not park: each wait tests its condition again.
 */
  struct msg_slot *ms;
  unsigned next = (IPC_STATUS_SEQ(status) + 1) & IPC_STATUS_SEQ_MASK;

  msg_seq = next;
  msg_seq_valid = TRUE;
  __sync_synchronize();
  ms = &msg_slots[next % MSG_SLOTS];
  if (ms->ms_seq == next && ms->ms_thread != NULL)
	(void) _ipc_unpark(ms->ms_thread->vt_lid, NULL);
}

static void lock_wait(struct vthread *t, unsigned ticket)
{
/* Wait until 'ticket' has the VFS lock, and restore the globals of 't'. */
  struct lock_slot *ls;
  int i;

  for (i = 0; i < LOCK_SPINS && lock_serving != ticket; i++)
	__asm volatile("pause");
  if (lock_serving != ticket) {
	/* Park in the slot. lock_give() changes 'lock_serving' and then
	 * reads the slot; this thread writes the slot and then reads
	 * 'lock_serving': one of the two sees the change of the other.
	 */
	ls = &lock_slots[ticket % LOCK_SLOTS];
	ls->ls_thread = t;
	__sync_synchronize();
	ls->ls_ticket = ticket;
	__sync_synchronize();
	while (lock_serving != ticket)
		park();
  }
  __sync_synchronize();
  cur = t;
  self = t->vt_self;
  fp = t->vt_fp;
  err_code = t->vt_err_code;
  m_in = t->vt_m_in;
  taker = t->vt_taker;
}

static void lock_take(struct vthread *t)
{
/* Take the VFS lock for thread 't'. */
  lock_wait(t, __sync_fetch_and_add(&lock_next, 1));
}

static void lock_take_msg(struct vthread *t, int status)
{
/* Take the VFS lock for thread 't', which received a message with IPC status
 * 'status'.
 */
  unsigned ticket;

  msg_turn(t, status);
  ticket = __sync_fetch_and_add(&lock_next, 1);
  msg_done(status);
  lock_wait(t, ticket);
}

static void lock_give(void)
{
/* Save the globals of the current thread, and give the VFS lock to the
 * thread with the next ticket. An unpark can come to a thread that does
 * not park: each wait tests its condition again.
 */
  struct lock_slot *ls;
  unsigned next;

  cur->vt_self = self;
  cur->vt_fp = fp;
  cur->vt_err_code = err_code;
  cur->vt_m_in = m_in;
  cur->vt_taker = taker;
  next = lock_serving + 1;
  __sync_synchronize();
  lock_serving = next;
  __sync_synchronize();
  ls = &lock_slots[next % LOCK_SLOTS];
  if (ls->ls_ticket == next)
	(void) _ipc_unpark(ls->ls_thread->vt_lid, NULL);
}

/*===========================================================================*
 *				wait_add, wait_take			     *
 *===========================================================================*/
static void wait_add(struct vwait *w, struct vthread *t)
{
  struct vthread **tp;

  for (tp = &w->vw_head; *tp != NULL; tp = &(*tp)->vt_next)
	;
  t->vt_next = NULL;
  *tp = t;
}

static struct vthread *wait_take(struct vwait *w)
{
  struct vthread *t;

  if ((t = w->vw_head) != NULL) {
	w->vw_head = t->vt_next;
	t->vt_next = NULL;
  }
  return t;
}

/*===========================================================================*
 *				block, wake				     *
 *===========================================================================*/
static void wake(struct vthread *t)
{
/* End the wait of thread 't'. It runs when it gets the VFS lock. */
  assert(t->vt_blocked);
  if (t->vt_worker)
	running++;
  t->vt_blocked = FALSE;
  __sync_synchronize();
  (void) _ipc_unpark(t->vt_lid, NULL);
}

static void block(struct vwait *w)
{
/* Wait in 'w' until another thread calls wake() for the current thread. A
 * reply of the thread goes first: the thread sends its own reply only after
 * the work for that call is done, thus the next call of the process can
 * come at once.
 */
  struct vthread *t = cur, *m;

  flush_reply();
  wait_add(w, t);
  t->vt_blocked = TRUE;
  if (t->vt_worker && --running == 0 && (m = wait_take(&idle_wait)) != NULL)
	wake(m);
  lock_give();
  while (t->vt_blocked)
	park();
  lock_take(t);
}

/*===========================================================================*
 *				mutex_*					     *
 *===========================================================================*/
int mutex_init(mutex_t *m, void *UNUSED(attr))
{
  m->m_owner = NULL;
  m->m_wait.vw_head = NULL;
  return 0;
}

int mutex_destroy(mutex_t *m)
{
  if (m->m_owner != NULL)
	return -EBUSY;
  return 0;
}

int mutex_lock(mutex_t *m)
{
  if (m->m_owner == NULL) {
	m->m_owner = cur;
	return 0;
  }
  if (m->m_owner == cur)
	return -EDEADLK;
  block(&m->m_wait);
  /* mutex_unlock() gave the mutex to this thread. */
  assert(m->m_owner == cur);
  return 0;
}

int mutex_trylock(mutex_t *m)
{
  if (m->m_owner == cur)
	return -EDEADLK;
  if (m->m_owner != NULL)
	return -EBUSY;
  m->m_owner = cur;
  return 0;
}

int mutex_unlock(mutex_t *m)
{
  struct vthread *t;

  if (m->m_owner != cur)
	return -EPERM;
  /* Give the mutex to the thread that waited the longest. */
  if ((t = wait_take(&m->m_wait)) != NULL) {
	m->m_owner = t;
	wake(t);
  } else
	m->m_owner = NULL;
  return 0;
}

static void wait_remove(struct vwait *w, struct vthread *t)
{
  struct vthread **tp;

  for (tp = &w->vw_head; *tp != NULL; tp = &(*tp)->vt_next) {
	if (*tp == t) {
		*tp = t->vt_next;
		t->vt_next = NULL;
		return;
	}
  }
}

/*===========================================================================*
 *				cond_*					     *
 *===========================================================================*/
int cond_init(cond_t *c, void *UNUSED(attr))
{
  c->c_wait.vw_head = NULL;
  return 0;
}

int cond_destroy(cond_t *c)
{
  if (c->c_wait.vw_head != NULL)
	return -EBUSY;
  return 0;
}

int cond_wait(cond_t *c, mutex_t *m)
{
  int r;

  if ((r = mutex_unlock(m)) != 0)
	return r;
  block(&c->c_wait);
  return mutex_lock(m);
}

int cond_wait_pool(cond_t *c, mutex_t *m, message *msg, int *status)
{
/* Wait as cond_wait(), and receive a request for VFS in the meantime.
 * Return 1 if a message came in 'msg', 0 if it did not. A message and a
 * signal of 'c' can both come.
 */
  struct vthread *t = cur, *w;
  struct reply_slot rs;
  int r, got = 0, send_r = OK;

  assert(t->vt_worker);
  if ((r = mutex_unlock(m)) != 0)
	return r;

  /* The work of the worker is done: its reply goes with the first receive
   * (POOLREPLYREC), in one kernel call.
   */
  rs = t->vt_reply;
  t->vt_reply.rs_dest = NONE;

  wait_add(&c->c_wait, t);
  t->vt_blocked = TRUE;
  if (--running == 0 && (w = wait_take(&idle_wait)) != NULL)
	wake(w);
  lock_give();
  for (;;) {
	if (!t->vt_blocked && !got) {
		/* cond_signal() came; an earlier park took its unpark. */
		if (rs.rs_dest != NONE && send_r == OK)
			send_r = ipc_sendnb(rs.rs_dest, &rs.rs_msg);
		break;
	}
	if (rs.rs_dest != NONE && send_r == OK) {
		*msg = rs.rs_msg;
		msg->m_source = NONE;
		r = _ipc_pool_replyrec(rs.rs_dest, msg, status);
		if (r != OK && r != EINTR) {
			send_r = r;	/* the send failed */
			continue;
		}
		rs.rs_dest = NONE;
	} else {
		msg->m_source = NONE;
		r = _ipc_pool_receive(ANY, msg, status);
	}
	if (r == OK) {
		if (msg->m_source == NONE)
			panic("VFS: POOLRECV gave OK without a message");
		got = 1;
		break;
	}
	if (r != EINTR)
		panic("VFS: POOLRECV failed: %d", r);
	if (!t->vt_blocked)
		break;		/* cond_signal() */
  }
  if (got)
	lock_take_msg(t, *status);
  else
	lock_take(t);
  if (send_r != OK)
	reply_failed(&rs, send_r);
  if (got && t->vt_blocked) {
	/* The message came first: the thread does not wait now. */
	wait_remove(&c->c_wait, t);
	t->vt_blocked = FALSE;
	running++;
  }
  if ((r = mutex_lock(m)) != 0)
	return r;
  return got;
}

int cond_signal(cond_t *c)
{
  struct vthread *t;

  if ((t = wait_take(&c->c_wait)) != NULL)
	wake(t);
  return 0;
}

/*===========================================================================*
 *				thread_init_main			     *
 *===========================================================================*/
void thread_init_main(void)
{
/* Make the calling thread the main thread of VFS, with the VFS lock. */
  int i;

  for (i = 0; i < MSG_SLOTS; i++)
	msg_slots[i].ms_seq = MSG_SLOT_FREE;
  if (_minix_ipcvecs.park == NULL || _minix_ipcvecs.unpark == NULL ||
      _minix_ipcvecs.pool_receive == NULL ||
      _minix_ipcvecs.pool_replyrec == NULL)
	panic("VFS: the kernel has no park and pool calls");
  main_vt.vt_lid = sef_self();
  main_vt.vt_worker = FALSE;
  main_vt.vt_reply.rs_dest = NONE;
  lock_take(&main_vt);
}

/*===========================================================================*
 *				thread_start				     *
 *===========================================================================*/
static struct vthread *start_vt;
static void *(*start_func)(void *);
static void *start_arg;

static void thread_entry(void)
{
/* The first function of a new thread. thread_start() waits until the
 * thread has its arguments.
 */
  struct vthread *vt = start_vt;
  void *(*func)(void *) = start_func;
  void *arg = start_arg;

  __sync_synchronize();
  start_vt = NULL;
  lock_take(vt);
  (void) func(arg);
  panic("VFS: a worker thread returned");
}

int thread_start(struct vthread *vt, void *(*func)(void *), void *arg)
{
/* Start a worker thread. It runs when the caller waits. */
  message m;
  uintptr_t sp;
  int r;

  if (nr_stacks >= NR_WTHREADS)
	return -ENOMEM;
  vt->vt_worker = TRUE;
  vt->vt_blocked = FALSE;
  vt->vt_next = NULL;
  vt->vt_self = NULL;
  vt->vt_fp = NULL;
  vt->vt_err_code = OK;
  vt->vt_lid = NONE;
  vt->vt_reply.rs_dest = NONE;

  /* The thread starts with a return address of 0 on its stack, at the
   * alignment of a function call.
   */
  sp = ((uintptr_t) &stacks[nr_stacks][TH_STACKSIZE]) & ~(uintptr_t) 15;
  sp -= sizeof(uintptr_t);
  *(uintptr_t *) sp = 0;

  start_vt = vt;
  start_func = func;
  start_arg = arg;
  __sync_synchronize();

  memset(&m, 0, sizeof(m));
  m.m_lc_pm_thread.entry = (vir_bytes) thread_entry;
  m.m_lc_pm_thread.stack = (vir_bytes) sp;
  m.m_lc_pm_thread.lid = (vir_bytes) &vt->vt_lid;
  if ((r = _taskcall(PM_PROC_NR, PM_THREAD_CREATE, &m)) < 0)
	return r;
  vt->vt_lid = r;
  nr_stacks++;
  running++;

  /* The new thread takes its arguments before it waits for the lock. */
  while (start_vt != NULL)
	__asm volatile("pause");
  return 0;
}

/*===========================================================================*
 *				thread_end				     *
 *===========================================================================*/
void thread_end(void)
{
/* The calling worker stops: VFS does not end its threads. */
  struct vwait never = { NULL };

  block(&never);
  panic("VFS: a stopped worker thread runs");
}

/*===========================================================================*
 *				thread_yield				     *
 *===========================================================================*/
void thread_yield(void)
{
/* The main thread waits until all workers wait. */
  assert(cur == &main_vt);
  while (running > 0)
	block(&idle_wait);
}

/*===========================================================================*
 *				thread_release, thread_acquire		     *
 *===========================================================================*/
void thread_release(void)
{
/* The main thread releases the VFS lock before it receives: the workers can
 * run in the meantime.
 */
  assert(cur == &main_vt);
  lock_give();
}

void thread_acquire(int status)
{
/* The main thread takes the VFS lock again after it received a message with
 * IPC status 'status'.
 */
  lock_take_msg(&main_vt, status);
}

void thread_msg_handled(int status)
{
/* SEF handled the message with IPC status 'status' in the receive of the
 * main thread: the next messages need not wait for it.
 */
  msg_turn(&main_vt, status);
  msg_done(status);
}

/*===========================================================================*
 *				thread_reply_slot			     *
 *===========================================================================*/
struct reply_slot *thread_reply_slot(void)
{
/* The reply that waits for the current thread. */
  return &cur->vt_reply;
}

#else /* !VFS_KERNEL_THREADS */

static mthread_attr_t tattr;
static struct reply_slot reply_slot = { NONE };

struct reply_slot *thread_reply_slot(void)
{
/* One reply waits for all threads: the main thread sends it when it
 * receives.
 */
  return &reply_slot;
}

void thread_init_main(void)
{
  if (mthread_attr_init(&tattr) != 0)
	panic("failed to initialize attribute");
  if (mthread_attr_setstacksize(&tattr, TH_STACKSIZE) != 0)
	panic("couldn't set default thread stack size");
}

int thread_start(struct vthread *vt, void *(*func)(void *), void *arg)
{
  return mthread_create(&vt->vt_tid, &tattr, func, arg);
}

void thread_end(void)
{
}

void thread_yield(void)
{
  mthread_yield_all();
}

void thread_release(void)
{
}

void thread_acquire(int UNUSED(status))
{
}

void thread_msg_handled(int UNUSED(status))
{
}

int cond_wait_pool(cond_t *c, mutex_t *m, message *UNUSED(msg),
	int *UNUSED(status))
{
  return cond_wait(c, m) == 0 ? 0 : -1;
}

#endif /* VFS_KERNEL_THREADS */

/*===========================================================================*
 *				thread_id				     *
 *===========================================================================*/
thread_t thread_id(void)
{
/* The number of the current worker, or -1 for the main thread. */
  return (self != NULL ? self->w_tid : -1);
}
