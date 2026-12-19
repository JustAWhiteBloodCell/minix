/*
 * The locks and sleep(9) of libfbsdkpi.
 *
 * mutex(9): the word mtx_lock has the owner thread and the flags, as in
 * FreeBSD, thus mtx_owned() and mtx_assert() of the headers work. A thread
 * takes a free mutex with an atomic operation. A thread that finds the
 * mutex owned sets MTX_CONTESTED and waits in the wait queue of the
 * mutex (fbsdkpi_host.h); the owner then frees the mutex in the wait
 * queue and wakes up the waiters. A spin mutex is a sleep mutex here:
 * the threads of a process can sleep at all times.
 *
 * sleep(9): a thread locks the bucket of the sleep channel before it
 * releases its interlock, thus a wakeup(9) after the release finds the
 * thread in the bucket. A wakeup wakes up all threads of the bucket.
 * Signals (PCATCH) have no effect.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/time.h>

#include "fbsdkpi_host.h"

#define	mtxlock2mtx(c)	(__containerof(c, struct mtx, mtx_lock))

struct mtx Giant;
MTX_SYSINIT(Giant, &Giant, "Giant", MTX_DEF | MTX_RECURSE);

static void	lock_mtx(struct lock_object *, uintptr_t);
static uintptr_t unlock_mtx(struct lock_object *);
static int	owner_mtx(const struct lock_object *, struct thread **);
static void	assert_mtx(const struct lock_object *, int);

struct lock_class lock_class_mtx_sleep = {
	.lc_name = "sleep mutex",
	.lc_flags = LC_SLEEPLOCK | LC_RECURSABLE,
	.lc_assert = assert_mtx,
	.lc_lock = lock_mtx,
	.lc_owner = owner_mtx,
	.lc_unlock = unlock_mtx,
};

struct lock_class lock_class_mtx_spin = {
	.lc_name = "spin mutex",
	.lc_flags = LC_SPINLOCK | LC_RECURSABLE,
	.lc_assert = assert_mtx,
	.lc_lock = lock_mtx,
	.lc_owner = owner_mtx,
	.lc_unlock = unlock_mtx,
};

struct lock_class *lock_classes[LOCK_CLASS_MAX + 1] = {
	&lock_class_mtx_spin,
	&lock_class_mtx_sleep,
};

void
lock_init(struct lock_object *lock, struct lock_class *class,
    const char *name, const char *type __unused, int flags)
{
	int i;

	for (i = 0; i < LOCK_CLASS_MAX; i++)
		if (lock_classes[i] == class)
			break;
	if (i == LOCK_CLASS_MAX)
		panic("lock_init: lock class %s is not known", class->lc_name);
	lock->lo_name = name;
	lock->lo_flags = (flags & LO_CLASSFLAGS) | LO_INITIALIZED |
	    (i << LO_CLASSSHIFT);
	lock->lo_data = 0;
	lock->lo_witness = NULL;
}

void
lock_destroy(struct lock_object *lock)
{

	lock->lo_flags &= ~LO_INITIALIZED;
}

void
_mtx_init(volatile uintptr_t *c, const char *name, const char *type,
    int opts)
{
	struct mtx *m = mtxlock2mtx(c);
	int flags;

	flags = 0;
	if (opts & MTX_RECURSE)
		flags |= LO_RECURSABLE;
	if (opts & MTX_NEW)
		flags |= LO_NEW;
	lock_init(&m->lock_object, (opts & MTX_SPIN) ? &lock_class_mtx_spin :
	    &lock_class_mtx_sleep, name, type, flags);
	m->mtx_lock = MTX_UNOWNED;
}

void
_mtx_destroy(volatile uintptr_t *c)
{
	struct mtx *m = mtxlock2mtx(c);

	if (m->mtx_lock != MTX_UNOWNED)
		panic("mtx_destroy: mutex %s is owned",
		    m->lock_object.lo_name);
	m->mtx_lock = MTX_DESTROYED;
	lock_destroy(&m->lock_object);
}

void
mtx_sysinit(const void *arg)
{
	const struct mtx_args *margs = arg;

	mtx_init((struct mtx *)margs->ma_mtx, margs->ma_desc, NULL,
	    margs->ma_opts);
}

/* Take the mutex for td. The owner of a mutex with LO_RECURSABLE can take
 * it again.
 */
static void
mtx_take(struct mtx *m, struct thread *td)
{
	uintptr_t v;

	for (;;) {
		v = MTX_UNOWNED;
		if (atomic_fcmpset_acq_ptr(&m->mtx_lock, &v, (uintptr_t)td))
			return;
		if (lv_mtx_owner(v) == td) {
			if ((m->lock_object.lo_flags & LO_RECURSABLE) == 0)
				panic("mutex %s: recursion on a mutex that "
				    "cannot recurse", m->lock_object.lo_name);
			m->mtx_recurse++;
			atomic_set_ptr(&m->mtx_lock, MTX_RECURSED);
			return;
		}
		if (v & MTX_DESTROYED)
			panic("mutex %s: lock of a destroyed mutex",
			    m->lock_object.lo_name);
		fbsdkpi_host_wq_lock(FBSDKPI_WQ_LOCK, &m->mtx_lock);
		v = m->mtx_lock;
		if (v != MTX_UNOWNED && ((v & MTX_CONTESTED) != 0 ||
		    atomic_cmpset_ptr(&m->mtx_lock, v, v | MTX_CONTESTED)))
			fbsdkpi_host_wq_wait(FBSDKPI_WQ_LOCK, &m->mtx_lock, 0);
		fbsdkpi_host_wq_unlock(FBSDKPI_WQ_LOCK, &m->mtx_lock);
	}
}

static void
mtx_release(struct mtx *m, struct thread *td)
{
	uintptr_t v;

	v = m->mtx_lock;
	if (lv_mtx_owner(v) != td)
		panic("mutex %s: unlock by a thread that does not own it",
		    m->lock_object.lo_name);
	if (m->mtx_recurse > 0) {
		if (--m->mtx_recurse == 0)
			atomic_clear_ptr(&m->mtx_lock, MTX_RECURSED);
		return;
	}
	if (atomic_cmpset_rel_ptr(&m->mtx_lock, (uintptr_t)td, MTX_UNOWNED))
		return;
	/* MTX_CONTESTED: threads wait. */
	fbsdkpi_host_wq_lock(FBSDKPI_WQ_LOCK, &m->mtx_lock);
	atomic_store_rel_ptr(&m->mtx_lock, MTX_UNOWNED);
	fbsdkpi_host_wq_wake(FBSDKPI_WQ_LOCK, &m->mtx_lock);
	fbsdkpi_host_wq_unlock(FBSDKPI_WQ_LOCK, &m->mtx_lock);
}

void
__mtx_lock_flags(volatile uintptr_t *c, int opts __unused,
    const char *file __unused, int line __unused)
{

	mtx_take(mtxlock2mtx(c), curthread);
}

void
__mtx_unlock_flags(volatile uintptr_t *c, int opts __unused,
    const char *file __unused, int line __unused)
{

	mtx_release(mtxlock2mtx(c), curthread);
}

void
__mtx_lock_spin_flags(volatile uintptr_t *c, int opts __unused,
    const char *file __unused, int line __unused)
{

	mtx_take(mtxlock2mtx(c), curthread);
}

void
__mtx_unlock_spin_flags(volatile uintptr_t *c, int opts __unused,
    const char *file __unused, int line __unused)
{

	mtx_release(mtxlock2mtx(c), curthread);
}

int
_mtx_trylock_flags_(volatile uintptr_t *c, int opts __unused,
    const char *file __unused, int line __unused)
{
	struct mtx *m = mtxlock2mtx(c);
	struct thread *td = curthread;
	uintptr_t v;

	v = MTX_UNOWNED;
	if (atomic_fcmpset_acq_ptr(&m->mtx_lock, &v, (uintptr_t)td))
		return (1);
	if (lv_mtx_owner(v) == td &&
	    (m->lock_object.lo_flags & LO_RECURSABLE) != 0) {
		m->mtx_recurse++;
		atomic_set_ptr(&m->mtx_lock, MTX_RECURSED);
		return (1);
	}
	return (0);
}

int
__mtx_trylock_spin_flags(volatile uintptr_t *c, int opts, const char *file,
    int line)
{

	return (_mtx_trylock_flags_(c, opts, file, line));
}

static void
lock_mtx(struct lock_object *lock, uintptr_t how __unused)
{

	mtx_take((struct mtx *)lock, curthread);
}

/* Release all recursion levels; the value tells lock_mtx() nothing. */
static uintptr_t
unlock_mtx(struct lock_object *lock)
{
	struct mtx *m = (struct mtx *)lock;

	if (m->mtx_recurse != 0)
		panic("mutex %s: sleep with a recursed mutex", lock->lo_name);
	mtx_release(m, curthread);
	return (0);
}

static int
owner_mtx(const struct lock_object *lock, struct thread **owner)
{
	const struct mtx *m = (const struct mtx *)lock;

	*owner = mtx_owner(m);
	return (m->mtx_lock != MTX_UNOWNED);
}

static void
assert_mtx(const struct lock_object *lock, int what)
{
	const struct mtx *m = (const struct mtx *)lock;

	if ((what & MA_OWNED) != 0 && mtx_owner(m) != curthread)
		panic("mutex %s is not owned", lock->lo_name);
	if ((what & MA_NOTOWNED) != 0 && mtx_owner(m) == curthread)
		panic("mutex %s is owned", lock->lo_name);
}

void
__mtx_assert(const volatile uintptr_t *c, int what, const char *file __unused,
    int line __unused)
{

	assert_mtx(&mtxlock2mtx(c)->lock_object, what);
}

/* The time of a sbintime_t in nanoseconds. */
static long long
sbt_to_ns(sbintime_t sbt)
{

	return ((long long)(sbt >> 32) * 1000000000LL +
	    (long long)(((sbt & 0xffffffffLL) * 1000000000LL) >> 32));
}

int
_sleep(const void *chan, struct lock_object *lock, int pri,
    const char *wmesg __unused, sbintime_t sbt, sbintime_t pr __unused,
    int flags)
{
	struct lock_class *class = NULL;
	uintptr_t how = 0;
	long long ns;
	int timedout;

	ns = 0;
	if (sbt != 0) {
		if ((flags & C_ABSOLUTE) != 0)
			sbt -= sbinuptime();
		ns = sbt_to_ns(sbt);
		if (ns <= 0)
			ns = 1;
	}
	fbsdkpi_host_wq_lock(FBSDKPI_WQ_SLEEP, chan);
	if (lock != NULL) {
		class = LOCK_CLASS(lock);
		how = class->lc_unlock(lock);
	}
	timedout = fbsdkpi_host_wq_wait(FBSDKPI_WQ_SLEEP, chan, ns);
	fbsdkpi_host_wq_unlock(FBSDKPI_WQ_SLEEP, chan);
	if (lock != NULL && (pri & PDROP) == 0)
		class->lc_lock(lock, how);
	return (timedout ? EWOULDBLOCK : 0);
}

/* pause(9): a sleep on a channel that no thread wakes up. */
static char pause_wchan;

int
pause_sbt(const char *wmesg, sbintime_t sbt, sbintime_t pr, int flags)
{

	return (_sleep(&pause_wchan, NULL, 0, wmesg, sbt, pr, flags));
}

void
wakeup(const void *chan)
{

	fbsdkpi_host_wq_lock(FBSDKPI_WQ_SLEEP, chan);
	fbsdkpi_host_wq_wake(FBSDKPI_WQ_SLEEP, chan);
	fbsdkpi_host_wq_unlock(FBSDKPI_WQ_SLEEP, chan);
}

void
wakeup_one(const void *chan)
{

	wakeup(chan);
}

void
wakeup_any(const void *chan)
{

	wakeup(chan);
}

/* The uptime is the time since the start of the process. */
void
binuptime(struct bintime *bt)
{
	long long ns;

	ns = fbsdkpi_host_uptime_ns();
	bt->sec = ns / 1000000000LL;
	/* 2^64 / 10^9 = 18446744073.709551616 */
	bt->frac = (uint64_t)(ns % 1000000000LL) * 18446744073ULL;
}

void
getbinuptime(struct bintime *bt)
{

	binuptime(bt);
}

void
nanouptime(struct timespec *ts)
{
	long long ns;

	ns = fbsdkpi_host_uptime_ns();
	ts->tv_sec = ns / 1000000000LL;
	ts->tv_nsec = ns % 1000000000LL;
}

void
getnanouptime(struct timespec *ts)
{

	nanouptime(ts);
}

void
microuptime(struct timeval *tv)
{
	long long ns;

	ns = fbsdkpi_host_uptime_ns();
	tv->tv_sec = ns / 1000000000LL;
	tv->tv_usec = (ns % 1000000000LL) / 1000;
}

void
getmicrouptime(struct timeval *tv)
{

	microuptime(tv);
}
