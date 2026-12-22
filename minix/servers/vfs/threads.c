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
 * VFS code, in exclusive mode or in shared mode (threads.h). The main thread
 * does not hold the lock while it receives (thread_release(),
 * thread_acquire()).
 *
 * Exclusive mode is a ticket lock: a thread that releases the lock gives it to
 * the thread that waited the longest for it. Shared mode is a flag of each
 * thread ('vt_shared'). A thread sets its flag and then tests that no thread
 * has or wants a ticket. A thread that wants exclusive mode takes a ticket and
 * then waits until all flags are clear. One of the two sees the change of the
 * other, thus shared mode and exclusive mode do not occur at the same time.
 *
 * If a thread has or wants a ticket, a thread that wants shared mode takes a
 * ticket too. When its ticket has the lock, it sets its flag and gives the
 * lock to the next ticket at once. Thus the threads get the lock in the order
 * of their tickets, no mode stops the other, and threads in shared mode with
 * successive tickets run at the same time.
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

/* The rounds that a thread in shared mode waits for the flag of a short change
 * by another thread (busy_enter()).
 */
#define BUSY_SPINS	500

/* The slots of the threads that wait for the VFS lock: more than the
 * threads of VFS.
 */
#define LOCK_SLOTS	32

/* The rounds that a thread waits on its CPU for its turn to take a ticket
 * for a message (msg_wait()) before it parks. The thread with the earlier
 * message can be on the same CPU: then only a park lets it run.
 */
#define MSG_TURN_SPINS	2000

/* The time that a parked thread waits for its turn. Each delivery number
 * comes to a thread of VFS, thus the wait ends when the thread with the
 * earlier message takes its ticket. That thread can stop for some seconds
 * when its CPU does not run it: processes of a higher priority use the CPU, or
 * the host does not run a virtual CPU. A short limit lets the later message go
 * first, and VFS then handles the messages of a driver in the wrong order. The
 * limit is a safety limit only: if a delivery number does not come, VFS writes
 * a message and continues.
 */
#define MSG_TURN_WAIT_S	30

/* The most messages after the first message that is not done, for which VFS can
 * write that they are done. A call of a user process waits if there are more:
 * MSG_WINDOW is less, because each thread can have received one more message.
 * At 1 million messages in a second, this is approximately 60 ms.
 */
#define MSG_DONES	(1 << 16)
#define MSG_WINDOW	(MSG_DONES - 2 * (NR_WTHREADS + 1))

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

/* The threads of VFS receive on different CPUs. The kernel gives each message a
 * delivery number (IPC_STATUS_SEQ()). VFS handles the messages of drivers and
 * services in this order: a thread that received one waits until each earlier
 * message is done, that is, until its thread has a ticket of the VFS lock or
 * has given the call to its worker.
 *
 * A call of a user process does not wait: its caller waits for the reply, thus
 * no earlier message can change the call. A notification does not wait and no
 * message waits for it: it has no data, and only the main thread receives it.
 * If all messages waited, one thread that does not run for some time (for
 * example because the host does not run its virtual CPU) would stop all others.
 * Each of them would park, and then each message would wait for the unpark of
 * the message before it.
 *
 * VFS uses the delivery numbers with all bits of an unsigned int (msg_number()).
 * 'msg_first' is the first message that is not done. msg_dones[N % MSG_DONES]
 * is N + 1 if message N is done.
 */
static volatile unsigned msg_first __aligned(64);
static volatile int msg_valid;		/* VFS has seen a delivery number */
static volatile int msg_waiters;	/* the threads that park in msg_wait() */
static volatile unsigned msg_dones[MSG_DONES] __aligned(64);
__CTASSERT(MSG_DONES < IPC_STATUS_SEQ_MASK / 2);

static struct vthread *volatile lock_drainer;	/* the thread that has the
						 * lock and waits for the end
						 * of shared mode */

struct vthread thread_main;		/* the main thread */
struct vthread *thread_table[NR_WTHREADS]; /* the workers, by their stack */
char thread_stacks[NR_WTHREADS][TH_STACKSIZE] __aligned(16);
static int nr_threads;			/* the workers in thread_table */

static struct vwait idle_wait;		/* the main thread in thread_yield() */
static int running;			/* workers that do not wait */

/*===========================================================================*
 *				lock_take, lock_give			     *
 *===========================================================================*/
static void park(void)
{
  int r;

  if ((r = _ipc_park(NONE, NULL)) != OK && r != EALREADY && r != EINTR)
	panic("VFS: park failed: %d", r);
}

static int msg_ordered(int status)
{
/* Return TRUE if the message with IPC status 'status' has a place in the order
 * of the messages: it is not a notification. A notification that is the first
 * message has the number of the message before it.
 */
  if (!is_ipc_notify(status))
	return TRUE;
  if (!msg_valid) {
	msg_first = IPC_STATUS_SEQ(status) + 1;
	msg_valid = TRUE;
  }
  return FALSE;
}

static unsigned msg_number(int status)
{
/* Return the number of the message with IPC status 'status'. It is before
 * 'msg_first' only if a wait for this message ended with a time-out. The main
 * thread receives the first message, before the workers receive.
 */
  unsigned first, ahead, seq = IPC_STATUS_SEQ(status);

  if (!msg_valid) {
	msg_first = seq;
	msg_valid = TRUE;
  }
  first = msg_first;
  ahead = (seq - first) & IPC_STATUS_SEQ_MASK;
  if (ahead < MSG_DONES)
	return first + ahead;
  return first - ((first - seq) & IPC_STATUS_SEQ_MASK);
}

static int msg_reached(unsigned n)
{
/* Return TRUE if all messages before message 'n' are done. */
  return (int) (msg_first - n) >= 0;
}

static void msg_unpark(struct vthread *t)
{
/* Unpark thread 't' if it parks in msg_wait() and its wait ends. An unpark can
 * come to a thread that does not park: each wait tests its condition again.
 */
  if (t != NULL && t->vt_msg_waits && msg_reached(t->vt_msg_until))
	(void) _ipc_unpark(t->vt_lid, NULL);
}

static void msg_advance(void)
{
/* Move 'msg_first' to the first message that is not done, and end the waits of
 * the threads that waited for this. Many threads can do this at the same time.
 *
 * A thread writes that its message is done and then reads 'msg_first'; this
 * function changes 'msg_first' and then reads if the next message is done. One
 * of the two sees the change of the other. The same applies to 'msg_first' and
 * 'msg_waiters'. Each atomic operation is a full barrier.
 */
  unsigned n;
  int i, moved = FALSE;

  while (n = msg_first, msg_dones[n % MSG_DONES] == n + 1)
	if (__sync_bool_compare_and_swap(&msg_first, n, n + 1))
		moved = TRUE;
  if (!moved || msg_waiters == 0)
	return;
  msg_unpark(&thread_main);
  for (i = 0; i < NR_WTHREADS; i++)
	msg_unpark(thread_table[i]);
}

static void msg_wait(struct vthread *t, unsigned n)
{
/* Thread 't' waits until all messages before message 'n' are done. */
  struct minix_park mp;
  unsigned first;
  int i, r;

  for (i = 0; i < MSG_TURN_SPINS && !msg_reached(n); i++)
	cpu_pause();
  if (msg_reached(n))
	return;

  t->vt_msg_until = n;
  t->vt_msg_waits = TRUE;
  __sync_fetch_and_add(&msg_waiters, 1);
  mp.mp_clock = CLOCK_MONOTONIC;
  mp.mp_flags = 0;
  mp.mp_sec = MSG_TURN_WAIT_S;
  mp.mp_nsec = 0;
  while (!msg_reached(n)) {
	first = msg_first;
	r = _ipc_park(NONE, &mp);
	if (r == ETIMEDOUT && !msg_reached(n) && msg_first == first) {
		printf("VFS: message %u is not done in %d s; the next "
		    "messages go first\n", first, MSG_TURN_WAIT_S);
		(void) __sync_bool_compare_and_swap(&msg_first, first,
		    first + 1);
		msg_advance();
	}
	/* The wait can end just after the time-out. */
	if (r != OK && r != EALREADY && r != EINTR && r != ETIMEDOUT)
		panic("VFS: park failed: %d", r);
  }
  __sync_fetch_and_sub(&msg_waiters, 1);
  t->vt_msg_waits = FALSE;
}

static void msg_done(unsigned n)
{
/* Message 'n' is done: it has its ticket, or the worker has the call. If VFS
 * did not wait for it (a time-out), a later message can use its element.
 */
  if (msg_reached(n + 1))
	return;
  msg_dones[n % MSG_DONES] = n + 1;
  __sync_synchronize();
  msg_advance();
}

/*===========================================================================*
 *				shared_enter, shared_leave		     *
 *===========================================================================*/
static void shared_leave(struct vthread *t)
{
/* Thread 't' releases the VFS lock in shared mode. */
  struct vthread *d;

  t->vt_shared = FALSE;
  __sync_synchronize();
  if ((d = lock_drainer) != NULL)
	(void) _ipc_unpark(d->vt_lid, NULL);
}

static int shared_try(struct vthread *t)
{
/* Take the VFS lock in shared mode for thread 't', if no thread has a ticket.
 * Return FALSE if a thread has one.
 */
  assert(!t->vt_shared);
  if (lock_next != lock_serving)
	return FALSE;
  t->vt_shared = TRUE;
  __sync_synchronize();
  if (lock_next == lock_serving)
	return TRUE;
  shared_leave(t);
  return FALSE;
}

static void shared_drain(struct vthread *t)
{
/* Thread 't' has the ticket of the VFS lock: wait until no thread is in
 * shared mode.
 */
  struct vthread *u;
  int i, n;

  for (n = 0; n < nr_threads; n++) {
	u = thread_table[n];
	for (i = 0; i < LOCK_SPINS && u->vt_shared; i++)
		cpu_pause();
	if (!u->vt_shared)
		continue;
	/* shared_leave() clears the flag and then reads 'lock_drainer';
	 * this thread writes 'lock_drainer' and then reads the flag.
	 */
	lock_drainer = t;
	__sync_synchronize();
	while (u->vt_shared)
		park();
	lock_drainer = NULL;
  }
}

static void lock_wait(struct vthread *t, unsigned ticket)
{
/* Wait until 'ticket' has the VFS lock. Threads can be in shared mode. */
  struct lock_slot *ls;
  int i;

  for (i = 0; i < LOCK_SPINS && lock_serving != ticket; i++)
	cpu_pause();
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
}

static void lock_give(void)
{
/* Give the VFS lock to the thread with the next ticket. An unpark can come to
 * a thread that does not park: each wait tests its condition again.
 */
  struct lock_slot *ls;
  unsigned next;

  next = lock_serving + 1;
  __sync_synchronize();
  lock_serving = next;
  __sync_synchronize();
  ls = &lock_slots[next % LOCK_SLOTS];
  if (ls->ls_ticket == next)
	(void) _ipc_unpark(ls->ls_thread->vt_lid, NULL);
}

static void lock_take(struct vthread *t)
{
/* Take the VFS lock in exclusive mode for thread 't'. */
  lock_wait(t, __sync_fetch_and_add(&lock_next, 1));
  shared_drain(t);
}

static void shared_enter(struct vthread *t)
{
/* Take the VFS lock in shared mode for thread 't'. */
  if (shared_try(t))
	return;
  lock_wait(t, __sync_fetch_and_add(&lock_next, 1));
  t->vt_shared = TRUE;
  lock_give();
}

static void lock_take_msg(struct vthread *t, const message *msg, int status)
{
/* Take the VFS lock for thread 't', which received message 'msg' with IPC
 * status 'status'. If the message is a call that can run in shared mode, take
 * the lock in shared mode and give the call to the worker of the thread. These
 * calls of user processes start in any order. The work of the other messages
 * starts in the order of the messages: the tickets are in this order, and
 * shared mode without a ticket starts only when the messages with a ticket
 * have started.
 */
  unsigned ticket, n;
  int shared = (msg != NULL && worker_call_shared(msg));

  if (!msg_ordered(status)) {
	lock_take(t);
	return;
  }
  n = msg_number(status);

  if (shared) {
	msg_wait(t, n - MSG_WINDOW);
	if (shared_try(t)) {
		if (worker_take_call(t->vt_self, msg)) {
			msg_done(n);
			return;
		}
		shared_leave(t);
	}
  }

  /* The message needs its place in the order. */
  msg_wait(t, n);
  if (shared && shared_try(t)) {
	if (worker_take_call(t->vt_self, msg)) {
		msg_done(n);
		return;
	}
	shared_leave(t);
	shared = FALSE;
  }
  ticket = __sync_fetch_and_add(&lock_next, 1);
  msg_done(n);
  lock_wait(t, ticket);
  if (shared) {
	t->vt_shared = TRUE;
	__sync_synchronize();
	if (worker_take_call(t->vt_self, msg)) {
		lock_give();
		return;
	}
	t->vt_shared = FALSE;
  }
  shared_drain(t);
}

/*===========================================================================*
 *				thread_exclusive			     *
 *===========================================================================*/
int thread_is_shared(void)
{
/* Tell if the current thread has the VFS lock in shared mode. */
  return thread_cur()->vt_shared;
}

int thread_exclusive(void)
{
/* Change the VFS lock of the current thread to exclusive mode. Return TRUE if
 * the thread was in shared mode: other threads can have changed the state of
 * VFS.
 */
  struct vthread *t = thread_cur();

  if (!t->vt_shared)
	return FALSE;
  shared_leave(t);
  lock_take(t);
  return TRUE;
}

/*===========================================================================*
 *				busy_enter, busy_leave			     *
 *===========================================================================*/
void busy_enter(volatile int *busy)
{
/* Start a short change of state that threads in shared mode have in common.
 * 'busy' is the flag of this state. Between this call and busy_leave(), a
 * thread must not wait and must not change its mode. The thread that has the
 * flag can stop to run: a thread that waits too long takes exclusive mode,
 * which waits for the end of the change without a spin. In exclusive mode no
 * thread has a flag.
 */
  int i;

  if (!thread_is_shared())
	return;
  for (i = 0; i < BUSY_SPINS; i++) {
	if (!*busy && __sync_lock_test_and_set(busy, 1) == 0)
		return;
	cpu_pause();
  }
  (void) thread_exclusive();
}

void busy_leave(volatile int *busy)
{
/* End the change of state of busy_enter(). */
  if (thread_is_shared())
	__sync_lock_release(busy);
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
 *				wake					     *
 *===========================================================================*/
static void wake(struct vthread *t)
{
/* End the wait of thread 't'. It runs when it gets the VFS lock. */
  assert(t->vt_blocked);
  if (t->vt_worker)
	__sync_fetch_and_add(&running, 1);
  t->vt_blocked = FALSE;
  __sync_synchronize();
  (void) _ipc_unpark(t->vt_lid, NULL);
}

/*===========================================================================*
 *				running_end				     *
 *===========================================================================*/
static void running_end(struct vthread *t)
{
/* Thread 't' starts to wait. If it is the last worker that runs, wake the main
 * thread in thread_yield(). VFS uses thread_yield() only while it starts, and
 * no thread is in shared mode then.
 */
  struct vthread *m;

  if (t->vt_worker && __sync_sub_and_fetch(&running, 1) == 0 &&
      !t->vt_shared && (m = wait_take(&idle_wait)) != NULL)
	wake(m);
}

/*===========================================================================*
 *				thread_leave, thread_enter		     *
 *===========================================================================*/
int thread_leave(void)
{
/* Release the VFS lock before a call that can wait. Return the mode for
 * thread_enter(). The reply of the thread goes first, as in block().
 */
  struct vthread *t = thread_cur();

  flush_reply();
  running_end(t);
  if (t->vt_shared) {
	shared_leave(t);
	return TRUE;
  }
  lock_give();
  return FALSE;
}

void thread_enter(int shared)
{
/* Take the VFS lock again after thread_leave(), in the same mode. */
  struct vthread *t = thread_cur();

  if (t->vt_worker)
	__sync_fetch_and_add(&running, 1);
  if (shared)
	shared_enter(t);
  else
	lock_take(t);
}

/*===========================================================================*
 *				block				     *
 *===========================================================================*/
static void block(struct vwait *w)
{
/* Wait in 'w' until another thread calls wake() for the current thread. A
 * reply of the thread goes first: the thread sends its own reply only after
 * the work for that call is done, thus the next call of the process can
 * come at once.
 */
  struct vthread *t = thread_cur();

  assert(!t->vt_shared);
  flush_reply();
  wait_add(w, t);
  t->vt_blocked = TRUE;
  running_end(t);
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

/* A thread in shared mode changes only a mutex without waiting threads, with
 * an atomic operation. The threads that wait change only in exclusive mode.
 */
int mutex_trylock(mutex_t *m)
{
  struct vthread *t = thread_cur(), *owner;

  owner = __sync_val_compare_and_swap(&m->m_owner, NULL, t);
  if (owner == t)
	return -EDEADLK;
  return owner == NULL ? 0 : -EBUSY;
}

int mutex_lock(mutex_t *m)
{
  int r;

  if ((r = mutex_trylock(m)) != -EBUSY)
	return r;
  /* The owner can release the mutex before this thread has exclusive mode. */
  if (thread_exclusive() && (r = mutex_trylock(m)) != -EBUSY)
	return r;
  block(&m->m_wait);
  /* mutex_unlock() gave the mutex to this thread. */
  assert(m->m_owner == thread_cur());
  return 0;
}

int mutex_unlock(mutex_t *m)
{
  struct vthread *t;

  if (m->m_owner != thread_cur())
	return -EPERM;
  if (m->m_wait.vw_head != NULL)
	(void) thread_exclusive();
  /* Give the mutex to the thread that waited the longest. */
  if ((t = wait_take(&m->m_wait)) != NULL) {
	m->m_owner = t;
	wake(t);
  } else {
	__sync_synchronize();
	m->m_owner = NULL;
  }
  return 0;
}

int mutex_has_waiters(mutex_t *m)
{
/* Tell if mutex_unlock() needs exclusive mode. */
  return m->m_wait.vw_head != NULL;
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
 * signal of 'c' can both come. If the thread is in shared mode after the wait,
 * its worker has the call of the message (lock_take_msg()).
 */
  struct vthread *t = thread_cur();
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
  running_end(t);
  if (t->vt_shared)
	shared_leave(t);
  else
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
	lock_take_msg(t, msg, *status);
  else
	lock_take(t);
  if (send_r != OK)
	reply_failed(&rs, send_r);
  if (got && t->vt_blocked) {
	/* The message came first: the thread does not wait now. */
	wait_remove(&c->c_wait, t);
	t->vt_blocked = FALSE;
	__sync_fetch_and_add(&running, 1);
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
  if (_minix_ipcvecs.park == NULL || _minix_ipcvecs.unpark == NULL ||
      _minix_ipcvecs.pool_receive == NULL ||
      _minix_ipcvecs.pool_replyrec == NULL)
	panic("VFS: the kernel has no park and pool calls");
  thread_main.vt_lid = sef_self();
  thread_main.vt_worker = FALSE;
  thread_main.vt_reply.rs_dest = NONE;
  lock_take(&thread_main);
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

  if (nr_threads >= NR_WTHREADS)
	return -ENOMEM;
  vt->vt_worker = TRUE;
  vt->vt_shared = FALSE;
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
  sp = ((uintptr_t) &thread_stacks[nr_threads][TH_STACKSIZE]) & ~(uintptr_t) 15;
  sp -= sizeof(uintptr_t);
  *(uintptr_t *) sp = 0;

  thread_table[nr_threads] = vt;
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
  nr_threads++;
  __sync_fetch_and_add(&running, 1);

  /* The new thread takes its arguments before it waits for the lock. */
  while (start_vt != NULL)
	cpu_pause();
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
  assert(thread_cur() == &thread_main);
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
  assert(thread_cur() == &thread_main);
  lock_give();
}

void thread_acquire(int status)
{
/* The main thread takes the VFS lock again after it received a message with
 * IPC status 'status'.
 */
  lock_take_msg(&thread_main, NULL, status);
}

void thread_msg_handled(int status)
{
/* SEF handled the message with IPC status 'status' in the receive of the
 * main thread: the next messages need not wait for it.
 */
  unsigned n;

  if (!msg_ordered(status))
	return;
  n = msg_number(status);
  msg_wait(&thread_main, n);
  msg_done(n);
}

/*===========================================================================*
 *				thread_reply_slot			     *
 *===========================================================================*/
struct reply_slot *thread_reply_slot(void)
{
/* The reply that waits for the current thread. */
  return &thread_cur()->vt_reply;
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

int thread_is_shared(void)
{
  return FALSE;
}

int thread_exclusive(void)
{
  return FALSE;
}

void busy_enter(volatile int *UNUSED(busy))
{
}

void busy_leave(volatile int *UNUSED(busy))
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
