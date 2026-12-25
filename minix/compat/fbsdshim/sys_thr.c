/*
 * Threads of FreeBSD programs: thr_new, thr_exit, thr_self, thr_kill and
 * the process-private operations of _umtx_op (docs/freebsd-compat.md).
 *
 * A FreeBSD thread is a MINIX thread (PM_THREAD_CREATE). Its FreeBSD
 * thread ID is its MINIX thread ID (its endpoint): PM writes it into
 * child_tid before the thread runs, as the FreeBSD kernel does.
 *
 * The waits of _umtx_op use a table of waiters in the shim and the PARK and
 * UNPARK calls of the kernel: the shim runs in the process, thus all
 * threads see the same table. A spin lock protects it. A thread parks only
 * after it is in the table, and the kernel keeps an unpark that comes
 * before the park, thus no wake-up is lost. A park can also end early (an
 * old unpark, a signal): the callers of _umtx_op check the word again, as
 * on FreeBSD.
 *
 * A wait on an object that other processes can share (WAIT_UINT, and the
 * objects with USYNC_PROCESS_SHARED) uses the WAITADDR and WAKEADDR calls
 * of the kernel instead: their key is the physical address of the word,
 * thus a wake-up from a different process comes. The kernel compares the
 * word with the expected value, as for the table.
 */
#include "shim.h"

#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/endpoint.h>
#include <minix/ipc.h>

#include <errno.h>
#include <fcntl.h>
#include <time.h>

/* struct thr_param of FreeBSD. */
struct fbsd_thr_param {
	uint64_t start_func;
	uint64_t arg;
	uint64_t stack_base;
	uint64_t stack_size;
	uint64_t tls_base;
	uint64_t tls_size;
	uint64_t child_tid;
	uint64_t parent_tid;
	int32_t flags;
	int32_t pad;
	uint64_t rtp;
	uint64_t spare[3];
};

/* thr_new(struct thr_param *param, int param_size) */
int
sys_thr_new(struct shim_frame *f)
{
	const struct fbsd_thr_param *tp = (const void *) f->rdi;
	message m;
	vir_bytes sp;
	int r;

	if ((int) f->rsi < (int) __builtin_offsetof(struct fbsd_thr_param, rtp))
		return FBSD_EINVAL;
	/* As cpu_set_upcall() of FreeBSD: the stack pointer is aligned, then
	 * it has room for a return address, which is 0.
	 */
	sp = ((tp->stack_base + tp->stack_size) & ~(vir_bytes) 15) - 8;
	*(uint64_t *) sp = 0;
	/* PM writes the thread ID (an int) to child_tid before the thread
	 * runs, as FreeBSD does; clear the long first. The thread can end
	 * before PM_THREAD_CREATE returns, and its thr_exit() then writes
	 * child_tid: the shim must not write it after the call. libthr gives
	 * the same address for parent_tid.
	 */
	if (tp->child_tid != 0)
		*(int64_t *) tp->child_tid = 0;
	memset(&m, 0, sizeof(m));
	m.m_lc_pm_thread.entry = tp->start_func;
	m.m_lc_pm_thread.stack = sp;
	m.m_lc_pm_thread.tls = tp->tls_base;
	m.m_lc_pm_thread.arg = tp->arg;
	m.m_lc_pm_thread.lid = tp->child_tid;
	if ((r = shim_call(PM_PROC_NR, PM_THREAD_CREATE, &m, &f->result)) != 0)
		return r;
	if (tp->parent_tid != 0 && tp->parent_tid != tp->child_tid)
		*(int64_t *) tp->parent_tid = (int64_t) (int) f->result;
	f->result = 0;
	return 0;
}

static int
lwp_self(void)
{
	message m;
	uint64_t lwp = 0;

	memset(&m, 0, sizeof(m));
	(void) shim_call(PM_PROC_NR, PM_THREAD_SELF, &m, &lwp);
	return (int) lwp;
}

/* thr_self(long *id) */
int
sys_thr_self(struct shim_frame *f)
{
	*(long *) f->rdi = lwp_self();
	f->result = 0;
	return 0;
}

/* thr_kill(long id, int sig) */
int
sys_thr_kill(struct shim_frame *f)
{
	message m;

	if (f->rsi == 0 || f->rsi > FBSD_SIG_LAST_SAME)
		return FBSD_EINVAL;
	memset(&m, 0, sizeof(m));
	m.m_lc_pm_lwp.lwp = (int) f->rdi;
	m.m_lc_pm_lwp.sig = (int) f->rsi;
	return shim_call(PM_PROC_NR, PM_THREAD_KILL, &m, &f->result);
}

/* thr_set_name(long id, const char *name) */
int
sys_thr_set_name(struct shim_frame *f)
{
	const char *name = (const char *) f->rsi;
	message m;
	size_t n = 0;

	while (name != NULL && name[n] != '\0')
		n++;
	memset(&m, 0, sizeof(m));
	m.m_lc_pm_lwp.lwp = (int) f->rdi;
	m.m_lc_pm_lwp.addr = (vir_bytes) name;
	m.m_lc_pm_lwp.count = (int) n;
	m.m_lc_pm_lwp.flags = PM_NAME_SET;
	return shim_call(PM_PROC_NR, PM_THREAD_NAME, &m, &f->result);
}

/* The table of waiters. A waiter is on the stack of its thread while it
 * waits.
 */
struct waiter {
	struct waiter *next;
	vir_bytes addr;		/* the word it waits on */
	int queue;		/* 0, or 1 for the writers of a rwlock */
	int lwp;		/* its thread */
	volatile int woken;
};

#define NBUCKETS	64

static struct waiter *buckets[NBUCKETS];
static volatile int table_lock;

static void
lock_table(void)
{
	while (__atomic_exchange_n(&table_lock, 1, __ATOMIC_ACQUIRE) != 0)
		while (__atomic_load_n(&table_lock, __ATOMIC_RELAXED) != 0)
			__asm__ volatile("pause");
}

static void
unlock_table(void)
{
	__atomic_store_n(&table_lock, 0, __ATOMIC_RELEASE);
}

static struct waiter **
bucket(vir_bytes addr)
{
	return &buckets[(addr >> 3) % NBUCKETS];
}

/* Make 'w' ready for the thread that calls. Call it before the table is
 * locked: it asks PM.
 */
static void
waiter_init(struct waiter *w)
{
	w->lwp = lwp_self();
	w->woken = 0;
}

/* With the table locked: put 'w' in the table. */
static void
enqueue(struct waiter *w, vir_bytes addr, int queue)
{
	struct waiter **b = bucket(addr);

	w->addr = addr;
	w->queue = queue;
	w->woken = 0;
	w->next = *b;
	*b = w;
}

/* With the table locked: remove 'w' if it is still in the table. */
static void
dequeue(struct waiter *w)
{
	struct waiter **pp;

	for (pp = bucket(w->addr); *pp != NULL; pp = &(*pp)->next) {
		if (*pp == w) {
			*pp = w->next;
			return;
		}
	}
}

/* With the table locked: take at most 'n' waiters on 'addr' in 'queue'
 * out of the table, and put their threads in 'lwps'. Return the number.
 */
static int
take(vir_bytes addr, int queue, int n, int *lwps, int max)
{
	struct waiter **pp, *w;
	int count = 0;

	for (pp = bucket(addr); *pp != NULL && count < n && count < max; ) {
		w = *pp;
		if (w->addr == addr && w->queue == queue) {
			*pp = w->next;
			w->woken = 1;
			lwps[count++] = w->lwp;
		} else
			pp = &w->next;
	}
	return count;
}

/* With the table locked: are there waiters on 'addr' in 'queue'? */
static int
waiting(vir_bytes addr, int queue)
{
	struct waiter *w;

	for (w = *bucket(addr); w != NULL; w = w->next)
		if (w->addr == addr && w->queue == queue)
			return 1;
	return 0;
}

static void
unpark_all(const int *lwps, int count)
{
	int i;

	for (i = 0; i < count; i++)
		(void) shim_ipc_unpark(lwps[i], NULL);
}

/* struct _umtx_time of FreeBSD, and the time-out argument of _umtx_op:
 * 'uaddr' (the size in uaddr1) points to a struct timespec (a relative
 * time) or to a struct _umtx_time.
 */
struct fbsd_umtx_time {
	int64_t sec, nsec;
	uint32_t flags;		/* UMTX_ABSTIME */
	uint32_t clockid;
};

#define FBSD_UMTX_ABSTIME	0x01

static int
timeout_in(uint64_t size, uint64_t addr, struct minix_park *mp)
{
	const struct fbsd_umtx_time *ut = (const void *) addr;

	if (addr == 0)
		return 0;
	memset(mp, 0, sizeof(*mp));
	mp->mp_clock = CLOCK_MONOTONIC;
	if (size > 16) {
		mp->mp_clock = ut->clockid == FBSD_CLOCK_REALTIME ?
		    CLOCK_REALTIME : CLOCK_MONOTONIC;
		if (ut->flags & FBSD_UMTX_ABSTIME)
			mp->mp_flags = TIMER_ABSTIME;
	}
	mp->mp_sec = ut->sec;
	mp->mp_nsec = ut->nsec;
	if (mp->mp_nsec < 0 || mp->mp_nsec >= 1000000000)
		return FBSD_EINVAL;
	return 1;
}

/* The result of a call of the kernel: the calls give -E or E. */
static int
kernel_errno(int r)
{
	return r < 0 ? -r : r;
}

/* Wait in the kernel while the 32-bit word at 'addr' has the value 'val',
 * until a wake-up, a signal or the time-out. Return 0 also if the word has
 * a different value, and for an early end: the callers examine the word
 * again.
 */
static int
shared_wait(volatile uint32_t *addr, uint32_t val, struct minix_park *mp)
{
	struct minix_waitaddr mw;
	int r;

	memset(&mw, 0, sizeof(mw));
	mw.mw_addr = (uint64_t) addr;
	mw.mw_value = val;
	if (mp != NULL) {
		mw.mw_flags = MW_TIMEOUT;
		mw.mw_park = *mp;
	}
	r = kernel_errno(shim_ipc_waitaddr(&mw));
	if (r == EFAULT) {
		/* The page is not present, or it is a copy-on-write page:
		 * a write makes it a page of this process.
		 */
		(void) __atomic_fetch_add(addr, 0, __ATOMIC_SEQ_CST);
		r = kernel_errno(shim_ipc_waitaddr(&mw));
	}
	switch (r) {
	case 0:
	case EAGAIN:
	case EALREADY:
		return 0;
	case ETIMEDOUT:
		return FBSD_ETIMEDOUT;
	case EINTR:
		return FBSD_EINTR;
	case EINVAL:
		return FBSD_EINVAL;
	default:
		return FBSD_EFAULT;
	}
}

/* Wake at most 'n' threads of all processes that wait in shared_wait() on
 * the word at 'addr'.
 */
static void
shared_wake(volatile uint32_t *addr, int n)
{
	if ((vir_bytes) addr % sizeof(uint32_t) != 0)
		return;
	if (kernel_errno(shim_ipc_wakeaddr(n, (vir_bytes) addr)) == EFAULT) {
		(void) __atomic_fetch_add(addr, 0, __ATOMIC_SEQ_CST);
		(void) shim_ipc_wakeaddr(n, (vir_bytes) addr);
	}
}

/* Park until a wake-up, a signal or the time-out. Then make sure that 'w'
 * is not in the table. Return 0, FBSD_EINTR or FBSD_ETIMEDOUT.
 */
static int
park(struct waiter *w, struct minix_park *mp)
{
	int r;

	r = shim_ipc_park(NONE, mp);
	lock_table();
	if (!w->woken)
		dequeue(w);
	unlock_table();
	if (w->woken)
		return 0;
	if (r == -ETIMEDOUT || r == ETIMEDOUT)
		return FBSD_ETIMEDOUT;
	if (r == -EINTR || r == EINTR)
		return FBSD_EINTR;
	return 0;
}

/* The operations of _umtx_op of FreeBSD 15. */
#define UMTX_OP_WAIT			2
#define UMTX_OP_WAKE			3
#define UMTX_OP_MUTEX_TRYLOCK		4
#define UMTX_OP_MUTEX_LOCK		5
#define UMTX_OP_MUTEX_UNLOCK		6
#define UMTX_OP_CV_WAIT			8
#define UMTX_OP_CV_SIGNAL		9
#define UMTX_OP_CV_BROADCAST		10
#define UMTX_OP_WAIT_UINT		11
#define UMTX_OP_RW_RDLOCK		12
#define UMTX_OP_RW_WRLOCK		13
#define UMTX_OP_RW_UNLOCK		14
#define UMTX_OP_WAIT_UINT_PRIVATE	15
#define UMTX_OP_WAKE_PRIVATE		16
#define UMTX_OP_MUTEX_WAIT		17
#define UMTX_OP_NWAKE_PRIVATE		21
#define UMTX_OP_MUTEX_WAKE2		22
#define UMTX_OP_SEM2_WAIT		23
#define UMTX_OP_SEM2_WAKE		24
#define UMTX_OP_SHM			25
#define UMTX_OP__32BIT			0x80000000U

#define UMUTEX_UNOWNED			0x0U
#define UMUTEX_CONTESTED		0x80000000U
#define UMUTEX_RB_OWNERDEAD		(UMUTEX_CONTESTED | 0x10)
#define UMUTEX_RB_NOTRECOV		(UMUTEX_CONTESTED | 0x11)
#define UMUTEX_PRIO_INHERIT		0x0004
#define UMUTEX_PRIO_PROTECT		0x0008
#define USYNC_PROCESS_SHARED		0x0001

/* struct umutex of FreeBSD. */
struct fbsd_umutex {
	volatile uint32_t m_owner;
	uint32_t m_flags;
	uint32_t m_ceilings[2];
	uint64_t m_rb_lnk;
	uint32_t m_spare[2];
};

/* Wait on 'addr' while the word there (32 or 64 bits) has the value
 * 'val'.
 */
static int
umtx_wait(vir_bytes addr, uint64_t val, int is32, struct minix_park *mp)
{
	struct waiter w;
	uint64_t cur;

	waiter_init(&w);
	lock_table();
	cur = is32 ? *(volatile uint32_t *) addr : *(volatile uint64_t *) addr;
	if (cur != (is32 ? (uint32_t) val : val)) {
		unlock_table();
		return 0;
	}
	enqueue(&w, addr, 0);
	unlock_table();
	return park(&w, mp);
}

static int
umtx_wake(vir_bytes addr, int queue, int n)
{
	int lwps[64], count, total = 0;

	do {
		lock_table();
		count = take(addr, queue, n - total, lwps, 64);
		unlock_table();
		unpark_all(lwps, count);
		total += count;
	} while (count == 64 && total < n);
	return total;
}

/* MUTEX_WAIT: wait until the mutex is free. Set UMUTEX_CONTESTED, so that
 * the owner calls MUTEX_WAKE2 at the unlock.
 */
static int
mutex_wait(struct fbsd_umutex *m, struct minix_park *mp)
{
	struct waiter w;
	uint32_t owner;

	if (m->m_flags & USYNC_PROCESS_SHARED) {
		for (;;) {
			owner = m->m_owner;
			if ((owner & ~UMUTEX_CONTESTED) == 0 ||
			    owner == UMUTEX_RB_OWNERDEAD ||
			    owner == UMUTEX_RB_NOTRECOV)
				return 0;
			if ((owner & UMUTEX_CONTESTED) ||
			    __atomic_compare_exchange_n(&m->m_owner, &owner,
			    owner | UMUTEX_CONTESTED, 0, __ATOMIC_ACQ_REL,
			    __ATOMIC_RELAXED))
				return shared_wait(&m->m_owner,
				    owner | UMUTEX_CONTESTED, mp);
		}
	}

	waiter_init(&w);
	lock_table();
	for (;;) {
		owner = m->m_owner;
		if ((owner & ~UMUTEX_CONTESTED) == 0 ||
		    owner == UMUTEX_RB_OWNERDEAD ||
		    owner == UMUTEX_RB_NOTRECOV) {
			unlock_table();
			return 0;
		}
		if ((owner & UMUTEX_CONTESTED) ||
		    __atomic_compare_exchange_n(&m->m_owner, &owner,
		    owner | UMUTEX_CONTESTED, 0, __ATOMIC_ACQ_REL,
		    __ATOMIC_RELAXED))
			break;
	}
	enqueue(&w, (vir_bytes) m, 0);
	unlock_table();
	return park(&w, mp);
}

/* MUTEX_WAKE2: wake one waiter. If more wait, the word keeps (or gets)
 * UMUTEX_CONTESTED, so that the next unlock wakes the next one. The kernel
 * does not tell if more threads wait on a shared mutex: all of them wake
 * up, and those that do not get the mutex set UMUTEX_CONTESTED again.
 */
static int
mutex_wake(struct fbsd_umutex *m)
{
	uint32_t owner;
	int lwp, count;

	if (m->m_flags & USYNC_PROCESS_SHARED) {
		shared_wake(&m->m_owner, 0x7fffffff);
		return 0;
	}

	lock_table();
	count = take((vir_bytes) m, 0, 1, &lwp, 1);
	if (waiting((vir_bytes) m, 0)) {
		owner = m->m_owner;
		while (!(owner & UMUTEX_CONTESTED) &&
		    !__atomic_compare_exchange_n(&m->m_owner, &owner,
		    owner | UMUTEX_CONTESTED, 0, __ATOMIC_ACQ_REL,
		    __ATOMIC_RELAXED))
			;
	}
	unlock_table();
	unpark_all(&lwp, count);
	return 0;
}

static int
mutex_lock(struct fbsd_umutex *m, int try, struct minix_park *mp)
{
	uint32_t id = (uint32_t) lwp_self(), owner;
	int r;

	for (;;) {
		owner = m->m_owner;
		if ((owner & ~UMUTEX_CONTESTED) == 0 &&
		    __atomic_compare_exchange_n(&m->m_owner, &owner,
		    owner | id, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
			return 0;
		if ((owner & ~UMUTEX_CONTESTED) == id)
			return FBSD_EDEADLK;
		if (try)
			return FBSD_EBUSY;
		if ((r = mutex_wait(m, mp)) != 0)
			return r;
	}
}

static int
mutex_unlock(struct fbsd_umutex *m)
{
	uint32_t id = (uint32_t) lwp_self(), owner;

	owner = m->m_owner;
	do {
		if ((owner & ~UMUTEX_CONTESTED) != id)
			return FBSD_EPERM;
	} while (!__atomic_compare_exchange_n(&m->m_owner, &owner,
	    UMUTEX_UNOWNED, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
	if (owner & UMUTEX_CONTESTED)
		return mutex_wake(m);
	return 0;
}

/* struct urwlock of FreeBSD. */
struct fbsd_urwlock {
	volatile int32_t rw_state;
	uint32_t rw_flags;
	volatile uint32_t rw_blocked_readers;
	volatile uint32_t rw_blocked_writers;
	uint32_t rw_spare[4];
};

#define URWLOCK_PREFER_READER	0x0002
#define URWLOCK_WRITE_OWNER	0x80000000U
#define URWLOCK_WRITE_WAITERS	0x40000000U
#define URWLOCK_READ_WAITERS	0x20000000U
#define URWLOCK_MAX_READERS	0x1fffffffU
#define URWLOCK_READER_COUNT(c)	((c) & URWLOCK_MAX_READERS)

#define Q_READERS	0
#define Q_WRITERS	1

static int
rw_cas(struct fbsd_urwlock *rw, uint32_t *old, uint32_t new)
{
	return __atomic_compare_exchange_n((volatile uint32_t *) &rw->rw_state,
	    old, new, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}

/* Wait for a shared rwlock that is busy for the caller: set the flag of
 * the waiters, and wait in the kernel while the state stays the same.
 */
static int
rw_shared_wait(struct fbsd_urwlock *rw, int write, uint32_t busy,
	struct minix_park *mp)
{
	volatile uint32_t *blocked = write ? &rw->rw_blocked_writers :
	    &rw->rw_blocked_readers;
	uint32_t state, next;
	int r;

	state = (uint32_t) rw->rw_state;
	if (!(state & busy & ~(write ? 0 : URWLOCK_MAX_READERS)))
		return 0;
	next = state | (write ? URWLOCK_WRITE_WAITERS : URWLOCK_READ_WAITERS);
	if (!rw_cas(rw, &state, next))
		return 0;
	(void) __atomic_add_fetch(blocked, 1, __ATOMIC_SEQ_CST);
	r = shared_wait((volatile uint32_t *) &rw->rw_state, next, mp);
	(void) __atomic_sub_fetch(blocked, 1, __ATOMIC_SEQ_CST);
	return r;
}

static int
rw_lock(struct fbsd_urwlock *rw, int write, uint64_t fflags,
	struct minix_park *mp)
{
	uint32_t state, busy;
	struct waiter w;
	int r, queue = write ? Q_WRITERS : Q_READERS;

	for (;;) {
		state = (uint32_t) rw->rw_state;
		if (write)
			busy = URWLOCK_WRITE_OWNER | URWLOCK_MAX_READERS;
		else if ((rw->rw_flags | fflags) & URWLOCK_PREFER_READER)
			busy = URWLOCK_WRITE_OWNER;
		else
			busy = URWLOCK_WRITE_OWNER | URWLOCK_WRITE_WAITERS;
		if (!(state & busy) || (!write &&
		    !(state & URWLOCK_WRITE_OWNER) &&
		    !(state & busy & ~URWLOCK_MAX_READERS))) {
			if (!write && URWLOCK_READER_COUNT(state) ==
			    URWLOCK_MAX_READERS)
				return FBSD_EAGAIN;
			if (rw_cas(rw, &state, write ? state |
			    URWLOCK_WRITE_OWNER : state + 1))
				return 0;
			continue;
		}
		if (rw->rw_flags & USYNC_PROCESS_SHARED) {
			if ((r = rw_shared_wait(rw, write, busy, mp)) != 0)
				return r;
			continue;
		}
		waiter_init(&w);
		lock_table();
		state = (uint32_t) rw->rw_state;
		if (!(state & busy & ~(write ? 0 : URWLOCK_MAX_READERS))) {
			unlock_table();
			continue;
		}
		if (!rw_cas(rw, &state, state | (write ? URWLOCK_WRITE_WAITERS :
		    URWLOCK_READ_WAITERS))) {
			unlock_table();
			continue;
		}
		if (write)
			rw->rw_blocked_writers++;
		else
			rw->rw_blocked_readers++;
		enqueue(&w, (vir_bytes) rw, queue);
		unlock_table();
		r = park(&w, mp);
		lock_table();
		if (write)
			rw->rw_blocked_writers--;
		else
			rw->rw_blocked_readers--;
		unlock_table();
		if (r != 0)
			return r;
	}
}

static int
rw_unlock(struct fbsd_urwlock *rw)
{
	uint32_t state, clear;
	int lwps[64], count = 0;

	state = (uint32_t) rw->rw_state;
	for (;;) {
		if (state & URWLOCK_WRITE_OWNER) {
			if (rw_cas(rw, &state, state & ~URWLOCK_WRITE_OWNER))
				break;
		} else if (URWLOCK_READER_COUNT(state) != 0) {
			if (rw_cas(rw, &state, state - 1))
				break;
		} else
			return FBSD_EPERM;
	}
	if (rw->rw_flags & USYNC_PROCESS_SHARED) {
		/* The kernel does not tell which threads wait: clear the
		 * flags of the waiters and wake all of them. Those that do
		 * not get the lock set the flags again.
		 */
		state = (uint32_t) rw->rw_state;
		while (URWLOCK_READER_COUNT(state) == 0 &&
		    !(state & URWLOCK_WRITE_OWNER) &&
		    (state & (URWLOCK_WRITE_WAITERS | URWLOCK_READ_WAITERS))) {
			if (rw_cas(rw, &state, state & ~(URWLOCK_WRITE_WAITERS |
			    URWLOCK_READ_WAITERS))) {
				shared_wake((volatile uint32_t *)
				    &rw->rw_state, 0x7fffffff);
				break;
			}
		}
		return 0;
	}
	lock_table();
	state = (uint32_t) rw->rw_state;
	if (URWLOCK_READER_COUNT(state) == 0 && !(state & URWLOCK_WRITE_OWNER)) {
		clear = 0;
		if (waiting((vir_bytes) rw, Q_WRITERS)) {
			count = take((vir_bytes) rw, Q_WRITERS, 1, lwps, 64);
			if (!waiting((vir_bytes) rw, Q_WRITERS))
				clear |= URWLOCK_WRITE_WAITERS;
		} else {
			count = take((vir_bytes) rw, Q_READERS, 64, lwps, 64);
			clear |= URWLOCK_WRITE_WAITERS;
			if (!waiting((vir_bytes) rw, Q_READERS))
				clear |= URWLOCK_READ_WAITERS;
		}
		while (!rw_cas(rw, &state, state & ~clear))
			;
	}
	unlock_table();
	unpark_all(lwps, count);
	return 0;
}

/* struct _usem2 of FreeBSD. */
struct fbsd_usem2 {
	volatile uint32_t count;
	uint32_t flags;
};

#define USEM_HAS_WAITERS	0x80000000U
#define USEM_COUNT(c)		((c) & ~USEM_HAS_WAITERS)

static int
sem2_wait(struct fbsd_usem2 *sem, struct minix_park *mp)
{
	struct waiter w;
	uint32_t c;

	if (sem->flags & USYNC_PROCESS_SHARED) {
		c = sem->count;
		while (USEM_COUNT(c) == 0 && !(c & USEM_HAS_WAITERS) &&
		    !__atomic_compare_exchange_n(&sem->count, &c,
		    c | USEM_HAS_WAITERS, 0, __ATOMIC_ACQ_REL,
		    __ATOMIC_RELAXED))
			;
		if (USEM_COUNT(c) != 0)
			return 0;
		return shared_wait(&sem->count, c | USEM_HAS_WAITERS, mp);
	}

	waiter_init(&w);
	lock_table();
	c = sem->count;
	while (USEM_COUNT(c) == 0 && !(c & USEM_HAS_WAITERS) &&
	    !__atomic_compare_exchange_n(&sem->count, &c, c | USEM_HAS_WAITERS,
	    0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
		;
	if (USEM_COUNT(c) != 0) {
		unlock_table();
		return 0;
	}
	enqueue(&w, (vir_bytes) sem, 0);
	unlock_table();
	return park(&w, mp);
}

/* SEM2_WAKE: wake one waiter, and clear USEM_HAS_WAITERS if no more wait.
 * For a shared semaphore, clear the flag and wake all waiters: a waiter
 * that does not get the semaphore sets the flag again.
 */
static int
sem2_wake(struct fbsd_usem2 *sem)
{
	uint32_t c;
	int lwp, count;

	if (sem->flags & USYNC_PROCESS_SHARED) {
		c = sem->count;
		while ((c & USEM_HAS_WAITERS) &&
		    !__atomic_compare_exchange_n(&sem->count, &c,
		    c & ~USEM_HAS_WAITERS, 0, __ATOMIC_ACQ_REL,
		    __ATOMIC_RELAXED))
			;
		shared_wake(&sem->count, 0x7fffffff);
		return 0;
	}

	lock_table();
	count = take((vir_bytes) sem, 0, 1, &lwp, 1);
	if (!waiting((vir_bytes) sem, 0)) {
		c = sem->count;
		while ((c & USEM_HAS_WAITERS) &&
		    !__atomic_compare_exchange_n(&sem->count, &c,
		    c & ~USEM_HAS_WAITERS, 0, __ATOMIC_ACQ_REL,
		    __ATOMIC_RELAXED))
			;
	}
	unlock_table();
	unpark_all(&lwp, count);
	return 0;
}

/* struct ucond of FreeBSD: a condition variable in the kernel, for
 * pthread_cond of process-shared conditions and pthread_barrier.
 */
struct fbsd_ucond {
	volatile uint32_t c_has_waiters;
	uint32_t c_flags;
	uint32_t c_clockid;
	volatile uint32_t c_spare[1];
};

/* The shim uses c_spare[0] of a shared condition as a sequence number: a
 * wake-up increments it. A waiter reads it before it unlocks the mutex,
 * thus it does not miss a wake-up that comes after the unlock.
 */
#define c_seq	c_spare[0]

#define CVWAIT_ABSTIME		0x02
#define CVWAIT_CLOCKID		0x04

/* CV_WAIT: unlock the mutex 'm' and wait on 'cv'. The waiter is in the
 * table before the unlock, thus a signal after the unlock wakes it. The
 * call returns with the mutex unlocked.
 */
static int
cv_wait(struct fbsd_ucond *cv, struct fbsd_umutex *m, struct minix_park *mp)
{
	struct waiter w;
	uint32_t seq;
	int r;

	if (cv->c_flags & USYNC_PROCESS_SHARED) {
		__atomic_store_n(&cv->c_has_waiters, 1, __ATOMIC_SEQ_CST);
		seq = __atomic_load_n(&cv->c_seq, __ATOMIC_SEQ_CST);
		if ((r = mutex_unlock(m)) != 0)
			return r;
		return shared_wait(&cv->c_seq, seq, mp);
	}

	waiter_init(&w);
	lock_table();
	__atomic_store_n(&cv->c_has_waiters, 1, __ATOMIC_RELEASE);
	enqueue(&w, (vir_bytes) cv, 0);
	unlock_table();
	if ((r = mutex_unlock(m)) != 0) {
		lock_table();
		if (!w.woken)
			dequeue(&w);
		unlock_table();
		return r;
	}
	return park(&w, mp);
}

/* CV_SIGNAL and CV_BROADCAST: wake one or all waiters of 'cv'. */
static int
cv_wake(struct fbsd_ucond *cv, int all)
{
	int lwp, count;

	if (cv->c_flags & USYNC_PROCESS_SHARED) {
		if (all)
			__atomic_store_n(&cv->c_has_waiters, 0,
			    __ATOMIC_SEQ_CST);
		(void) __atomic_fetch_add(&cv->c_seq, 1, __ATOMIC_SEQ_CST);
		shared_wake(&cv->c_seq, all ? 0x7fffffff : 1);
		return 0;
	}

	if (all) {
		lock_table();
		__atomic_store_n(&cv->c_has_waiters, 0, __ATOMIC_RELEASE);
		unlock_table();
		(void) umtx_wake((vir_bytes) cv, 0, 0x7fffffff);
		return 0;
	}
	lock_table();
	count = take((vir_bytes) cv, 0, 1, &lwp, 1);
	if (!waiting((vir_bytes) cv, 0))
		__atomic_store_n(&cv->c_has_waiters, 0, __ATOMIC_RELEASE);
	unlock_table();
	unpark_all(&lwp, count);
	return 0;
}

/* The time-out of CV_WAIT: a struct timespec, relative unless
 * CVWAIT_ABSTIME. The clock is c_clockid with CVWAIT_CLOCKID, else
 * CLOCK_REALTIME.
 */
static int
cv_timeout_in(const struct fbsd_ucond *cv, uint64_t flags, uint64_t addr,
	struct minix_park *mp)
{
	const struct timespec *ts = (const struct timespec *) addr;

	if (addr == 0)
		return 0;
	memset(mp, 0, sizeof(*mp));
	mp->mp_clock = (flags & CVWAIT_CLOCKID) &&
	    cv->c_clockid != FBSD_CLOCK_REALTIME ? CLOCK_MONOTONIC :
	    CLOCK_REALTIME;
	if (flags & CVWAIT_ABSTIME)
		mp->mp_flags = TIMER_ABSTIME;
	mp->mp_sec = ts->tv_sec;
	mp->mp_nsec = ts->tv_nsec;
	if (mp->mp_nsec < 0 || mp->mp_nsec >= 1000000000)
		return FBSD_EINVAL;
	return 1;
}

/* The flags of UMTX_OP_SHM. */
#define UMTX_SHM_CREAT		0x0001
#define UMTX_SHM_LOOKUP		0x0002
#define UMTX_SHM_DESTROY	0x0004
#define UMTX_SHM_ALIVE		0x0008

#define UMTX_SHM_DIRNAME	"/dev/shm"
#define UMTX_SHM_PREFIX		".umtx."
#define UMTX_SHM_DIR		UMTX_SHM_DIRNAME "/" UMTX_SHM_PREFIX
#define UMTX_SHM_SIZE		4096	/* PAGE_SIZE of FreeBSD */

static void
umtx_shm_close(int fd)
{
	struct shim_frame cf;

	memset(&cf, 0, sizeof(cf));
	cf.rdi = (uint64_t) fd;
	(void) sys_close(&cf);
}

/* Remove the page file 'name' in UMTX_SHM_DIRNAME if no process uses it.
 * A process that uses the page has it mapped (libthr keeps the mapping of
 * a shared object), or has a descriptor of it. Each mapping keeps an open
 * file in VM. Thus if the descriptor of this function is the only open file
 * of the page, the shared object at the key of the page does not exist any
 * more. A new object at the same key gets a new page.
 */
static void
umtx_shm_remove_unused(const char *name, size_t len)
{
	char path[sizeof(UMTX_SHM_DIR) + 16];
	struct shim_frame of;
	uint64_t refs;
	int fd;

	if (len != sizeof(UMTX_SHM_PREFIX) - 1 + 16)
		return;
	memcpy(path, UMTX_SHM_DIRNAME "/", sizeof(UMTX_SHM_DIRNAME));
	memcpy(path + sizeof(UMTX_SHM_DIRNAME), name, len);
	path[sizeof(UMTX_SHM_DIRNAME) + len] = '\0';

	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) path;
	of.rsi = FBSD_O_RDWR | FBSD_O_NOFOLLOW | FBSD_O_CLOEXEC;
	if (sys_open(&of) != 0)
		return;
	fd = (int) of.result;
	if (vfs_fcntl(fd, F_OPEN_FILES, 0, 0, &refs) == 0 && refs == 1) {
		memset(&of, 0, sizeof(of));
		of.rdi = (uint64_t) path;
		(void) sys_unlink(&of);
	}
	umtx_shm_close(fd);
}

/* Remove the pages of UMTX_OP_SHM that no process uses. The pages of
 * objects in memory that is free again stay otherwise, and fill
 * UMTX_SHM_DIRNAME.
 */
static void
umtx_shm_collect(void)
{
	char buf[2048];
	struct shim_frame of;
	const struct fbsd_dirent *d;
	size_t off;
	int fd;

	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) UMTX_SHM_DIRNAME;
	of.rsi = FBSD_O_DIRECTORY | FBSD_O_CLOEXEC;
	if (sys_open(&of) != 0)
		return;
	fd = (int) of.result;
	for (;;) {
		memset(&of, 0, sizeof(of));
		of.rdi = (uint64_t) fd;
		of.rsi = (uint64_t) buf;
		of.rdx = sizeof(buf);
		if (sys_getdirentries(&of) != 0 || of.result == 0)
			break;
		for (off = 0; off < of.result; off += d->d_reclen) {
			d = (const struct fbsd_dirent *) (buf + off);
			if (d->d_reclen == 0)
				break;
			if (d->d_namlen > sizeof(UMTX_SHM_PREFIX) - 1 &&
			    strncmp(d->d_name, UMTX_SHM_PREFIX,
			    sizeof(UMTX_SHM_PREFIX) - 1) == 0)
				umtx_shm_remove_unused(d->d_name,
				    d->d_namlen);
		}
	}
	umtx_shm_close(fd);
}

/* UMTX_OP_SHM: a page of shared memory for the shared object at 'key',
 * for example the data of a process-shared mutex of libthr. The page is a
 * file in /dev/shm with the key of ADDRKEY in its name: all processes that
 * map the memory at 'key' find the same file. CREAT and LOOKUP give a
 * descriptor of the page, DESTROY removes it. ALIVE always gives 0. A
 * page that no process uses goes away at a later CREAT (see
 * umtx_shm_collect()). The file has the mode 0600, thus only processes of
 * the same user share the object.
 */
static int
umtx_shm(uint64_t flags, vir_bytes key, uint64_t *result)
{
	static const char hex[] = "0123456789abcdef";
	char path[sizeof(UMTX_SHM_DIR) + 16];
	struct minix_addrkey ak;
	struct shim_frame of;
	int r, i, fd;

	switch (flags) {
	case UMTX_SHM_CREAT:
	case UMTX_SHM_LOOKUP:
	case UMTX_SHM_DESTROY:
		break;
	case UMTX_SHM_ALIVE:
		*result = 0;
		return 0;
	default:
		return FBSD_EINVAL;
	}
	if (key % sizeof(uint32_t) != 0)
		return FBSD_EINVAL;
	memset(&ak, 0, sizeof(ak));
	ak.ak_addr = key;
	if ((r = kernel_errno(shim_ipc_addrkey(&ak))) == EFAULT) {
		(void) __atomic_fetch_add((volatile uint32_t *) key, 0,
		    __ATOMIC_SEQ_CST);
		r = kernel_errno(shim_ipc_addrkey(&ak));
	}
	if (r != 0)
		return r == EINVAL ? FBSD_EINVAL : FBSD_EFAULT;

	memcpy(path, UMTX_SHM_DIR, sizeof(UMTX_SHM_DIR) - 1);
	for (i = 0; i < 16; i++)
		path[sizeof(UMTX_SHM_DIR) - 1 + i] =
		    hex[(ak.ak_key >> (60 - 4 * i)) & 0xf];
	path[sizeof(UMTX_SHM_DIR) - 1 + 16] = '\0';

	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) path;
	if (flags == UMTX_SHM_DESTROY) {
		r = sys_unlink(&of);
		return r == FBSD_ENOENT ? FBSD_ESRCH : r;
	}
	if (flags == UMTX_SHM_CREAT)
		umtx_shm_collect();
	of.rsi = FBSD_O_RDWR | FBSD_O_NOFOLLOW | FBSD_O_CLOEXEC |
	    (flags == UMTX_SHM_CREAT ? FBSD_O_CREAT : 0);
	of.rdx = 0600;
	if ((r = sys_open(&of)) != 0)
		return r == FBSD_ENOENT ? FBSD_ESRCH : r;
	fd = (int) of.result;

	/* Each process sets the size: a different process can map the page
	 * before the creator has set it.
	 */
	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) fd;
	of.rsi = UMTX_SHM_SIZE;
	if ((r = sys_ftruncate(&of)) != 0) {
		umtx_shm_close(fd);
		return r;
	}
	*result = (uint64_t) fd;
	return 0;
}

/* _umtx_op(void *obj, int op, u_long val, void *uaddr1, void *uaddr2) */
int
sys_umtx_op(struct shim_frame *f)
{
	vir_bytes obj = f->rdi;
	uint32_t op = (uint32_t) f->rsi & ~UMTX_OP__32BIT;
	uint64_t val = f->rdx;
	struct minix_park tm, *mp = NULL;
	void **list;
	int r, i, n;

	f->result = 0;
	switch (op) {
	case UMTX_OP_WAIT:
	case UMTX_OP_WAIT_UINT:
	case UMTX_OP_WAIT_UINT_PRIVATE:
	case UMTX_OP_MUTEX_WAIT:
	case UMTX_OP_MUTEX_LOCK:
	case UMTX_OP_RW_RDLOCK:
	case UMTX_OP_RW_WRLOCK:
	case UMTX_OP_SEM2_WAIT:
		if ((r = timeout_in(f->r10, f->r8, &tm)) < 0)
			return r;
		if (r > 0)
			mp = &tm;
		else if (r != 0)
			return r;
		break;
	}

	if (op == UMTX_OP_CV_WAIT) {
		struct fbsd_ucond *cv = (struct fbsd_ucond *) obj;

		if ((r = cv_timeout_in(cv, val, f->r8, &tm)) < 0)
			return r;
		if (r > 0)
			mp = &tm;
		return cv_wait(cv, (struct fbsd_umutex *) f->r10, mp);
	}

	switch (op) {
	case UMTX_OP_WAIT:
		return umtx_wait(obj, val, (f->rsi & UMTX_OP__32BIT) != 0, mp);
	case UMTX_OP_WAIT_UINT:
		return shared_wait((volatile uint32_t *) obj, (uint32_t) val, mp);
	case UMTX_OP_WAIT_UINT_PRIVATE:
		return umtx_wait(obj, val, 1, mp);
	case UMTX_OP_WAKE:
		/* A shared wake-up: for WAIT_UINT, and for UMTX_OP_WAIT in
		 * the process.
		 */
		n = (int) (val > 0x7fffffff ? 0x7fffffff : val);
		shared_wake((volatile uint32_t *) obj, n);
		(void) umtx_wake(obj, 0, n);
		return 0;
	case UMTX_OP_WAKE_PRIVATE:
		(void) umtx_wake(obj, 0, (int) (val > 0x7fffffff ? 0x7fffffff :
		    val));
		return 0;
	case UMTX_OP_NWAKE_PRIVATE:
		list = (void **) obj;
		for (i = 0; i < (int) val; i++)
			(void) umtx_wake((vir_bytes) list[i], 0, 0x7fffffff);
		return 0;
	case UMTX_OP_MUTEX_WAIT:
		return mutex_wait((struct fbsd_umutex *) obj, mp);
	case UMTX_OP_MUTEX_WAKE2:
		return mutex_wake((struct fbsd_umutex *) obj);
	case UMTX_OP_MUTEX_TRYLOCK:
		return mutex_lock((struct fbsd_umutex *) obj, 1, NULL);
	case UMTX_OP_MUTEX_LOCK:
		return mutex_lock((struct fbsd_umutex *) obj, 0, mp);
	case UMTX_OP_MUTEX_UNLOCK:
		return mutex_unlock((struct fbsd_umutex *) obj);
	case UMTX_OP_RW_RDLOCK:
		return rw_lock((struct fbsd_urwlock *) obj, 0, val, mp);
	case UMTX_OP_RW_WRLOCK:
		return rw_lock((struct fbsd_urwlock *) obj, 1, 0, mp);
	case UMTX_OP_RW_UNLOCK:
		return rw_unlock((struct fbsd_urwlock *) obj);
	case UMTX_OP_SEM2_WAIT:
		return sem2_wait((struct fbsd_usem2 *) obj, mp);
	case UMTX_OP_SEM2_WAKE:
		return sem2_wake((struct fbsd_usem2 *) obj);
	case UMTX_OP_CV_SIGNAL:
		return cv_wake((struct fbsd_ucond *) obj, 0);
	case UMTX_OP_CV_BROADCAST:
		return cv_wake((struct fbsd_ucond *) obj, 1);
	case UMTX_OP_SHM:
		return umtx_shm(val, (vir_bytes) f->r10, &f->result);
	default:
		return FBSD_EINVAL;
	}
}

/* thr_exit(long *state): write 1 to *state, wake the threads that wait on
 * it (pthread_join()), and end the thread.
 */
int
sys_thr_exit(struct shim_frame *f)
{
	message m;
	uint64_t res;

	if (f->rdi != 0) {
		__atomic_store_n((volatile long *) f->rdi, 1L, __ATOMIC_RELEASE);
		(void) umtx_wake(f->rdi, 0, 0x7fffffff);
	}
	memset(&m, 0, sizeof(m));
	(void) shim_call(PM_PROC_NR, PM_THREAD_EXIT, &m, &res);
	shim_abort("thr_exit returned\n");
}

/* thr_suspend(const struct timespec *timeout): wait until thr_wake(2) of
 * the caller, a signal or the time-out. The kernel keeps a wake-up that
 * comes before the wait.
 */
int
sys_thr_suspend(struct shim_frame *f)
{
	const struct timespec *ts = (const struct timespec *) f->rdi;
	struct minix_park mp;
	int r;

	if (ts != NULL) {
		memset(&mp, 0, sizeof(mp));
		mp.mp_clock = CLOCK_MONOTONIC;
		mp.mp_sec = ts->tv_sec;
		mp.mp_nsec = ts->tv_nsec;
	}
	r = shim_ipc_park(NONE, ts != NULL ? &mp : NULL);
	f->result = 0;
	if (r == -ETIMEDOUT)
		return FBSD_ETIMEDOUT;
	if (r == -EINTR)
		return FBSD_EINTR;
	return 0;
}

/* thr_wake(long id) */
int
sys_thr_wake(struct shim_frame *f)
{
	f->result = 0;
	if (shim_ipc_unpark((endpoint_t) f->rdi, NULL) != 0)
		return FBSD_ESRCH;
	return 0;
}

/* struct rtprio of FreeBSD. */
struct fbsd_rtprio {
	uint16_t type;
	uint16_t prio;
};

#define FBSD_RTP_LOOKUP		0
#define FBSD_RTP_SET		1
#define FBSD_RTP_PRIO_NORMAL	3

/* rtprio_thread(int function, lwpid_t lwpid, struct rtprio *rtp): all
 * threads have the normal time-sharing class. A program can set only that
 * class.
 */
int
sys_rtprio_thread(struct shim_frame *f)
{
	struct fbsd_rtprio *rtp = (struct fbsd_rtprio *) f->rdx;

	f->result = 0;
	switch ((int) f->rdi) {
	case FBSD_RTP_LOOKUP:
		rtp->type = FBSD_RTP_PRIO_NORMAL;
		rtp->prio = 0;
		return 0;
	case FBSD_RTP_SET:
		return rtp->type == FBSD_RTP_PRIO_NORMAL ? 0 : FBSD_EPERM;
	default:
		return FBSD_EINVAL;
	}
}
