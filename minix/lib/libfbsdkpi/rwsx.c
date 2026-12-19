/*
 * sx(9) and rwlock(9) of libfbsdkpi.
 *
 * The two locks have the same lock word as in FreeBSD: the owner thread of
 * an exclusive lock, or the number of shared owners with the bit
 * SX_LOCK_SHARED (RW_LOCK_READ). Thus sx_xlocked(), rw_wowned() and the
 * inline functions of the headers work. Both kinds of lock use the code of
 * this file:
 *   - A thread takes the lock with an atomic operation.
 *   - A thread that cannot take the lock sets the bit WAITERS
 *     (SX_LOCK_EXCLUSIVE_WAITERS, RW_LOCK_WRITE_WAITERS) and waits in the
 *     wait queue of the lock word (FBSDKPI_WQ_LOCK).
 *   - A release that clears WAITERS wakes up all waiters; a waiter that
 *     cannot take the lock sets WAITERS again.
 * Shared owners do not wait for exclusive waiters, thus a thread can take
 * a shared lock again while it has it.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/rwlock.h>
#include <sys/sx.h>

#include <machine/atomic.h>

#include "fbsdkpi_host.h"

#define LK_SHARED	0x01		/* SX_LOCK_SHARED, RW_LOCK_READ */
#define LK_WAITERS	0x04		/* the exclusive waiters bit */
#define LK_RECURSED	0x10
#define LK_FLAGMASK	0x1f
#define LK_ONE		(1 << 5)	/* one shared owner */
#define LK_UNLOCKED	LK_SHARED
#define LK_OWNER(v)	((v) & ~(uintptr_t)LK_FLAGMASK)

/* Wait until the lock word is not v. */
static void
lk_wait(volatile uintptr_t *w, uintptr_t v)
{

	fbsdkpi_host_wq_lock(FBSDKPI_WQ_LOCK, w);
	if ((v & LK_WAITERS) != 0 ||
	    atomic_cmpset_ptr(w, v, v | LK_WAITERS)) {
		if (*w == (v | LK_WAITERS))
			fbsdkpi_host_wq_wait(FBSDKPI_WQ_LOCK, w, 0);
	}
	fbsdkpi_host_wq_unlock(FBSDKPI_WQ_LOCK, w);
}

static void
lk_wake(volatile uintptr_t *w)
{

	fbsdkpi_host_wq_lock(FBSDKPI_WQ_LOCK, w);
	fbsdkpi_host_wq_wake(FBSDKPI_WQ_LOCK, w);
	fbsdkpi_host_wq_unlock(FBSDKPI_WQ_LOCK, w);
}

static int
lk_try_xlock(volatile uintptr_t *w, struct lock_object *lo)
{
	uintptr_t td = (uintptr_t)curthread;
	uintptr_t v = *w;

	if (LK_OWNER(v) == td && (lo->lo_flags & LO_RECURSABLE)) {
		lo->lo_data++;
		atomic_set_ptr(w, LK_RECURSED);
		return 1;
	}
	if ((v & ~(uintptr_t)LK_WAITERS) != LK_UNLOCKED)
		return 0;
	return atomic_cmpset_acq_ptr(w, v, td | (v & LK_WAITERS));
}

static void
lk_xlock(volatile uintptr_t *w, struct lock_object *lo)
{
	uintptr_t v;

	for (;;) {
		if (lk_try_xlock(w, lo))
			return;
		v = *w;
		if (LK_OWNER(v) == (uintptr_t)curthread)
			panic("%s: lock \"%s\" is already owned", __func__,
			    lo->lo_name);
		if ((v & ~(uintptr_t)LK_WAITERS) != LK_UNLOCKED)
			lk_wait(w, v);
	}
}

static void
lk_xunlock(volatile uintptr_t *w, struct lock_object *lo)
{
	uintptr_t v;

	if (lo->lo_data > 0) {
		if (--lo->lo_data == 0)
			atomic_clear_ptr(w, LK_RECURSED);
		return;
	}
	v = atomic_swap_ptr(w, LK_UNLOCKED);
	if (v & LK_WAITERS)
		lk_wake(w);
}

static int
lk_try_slock(volatile uintptr_t *w)
{
	uintptr_t v;

	for (;;) {
		v = *w;
		if ((v & LK_SHARED) == 0)
			return 0;
		if (atomic_cmpset_acq_ptr(w, v, v + LK_ONE))
			return 1;
	}
}

static void
lk_slock(volatile uintptr_t *w)
{
	uintptr_t v;

	for (;;) {
		if (lk_try_slock(w))
			return;
		v = *w;
		if ((v & LK_SHARED) == 0)
			lk_wait(w, v);
	}
}

static void
lk_sunlock(volatile uintptr_t *w)
{
	uintptr_t v, n;

	for (;;) {
		v = *w;
		if ((v & LK_SHARED) == 0 || LK_OWNER(v) == 0)
			panic("%s: the lock is not shared", __func__);
		n = LK_OWNER(v) == LK_ONE ? LK_UNLOCKED : v - LK_ONE;
		if (atomic_cmpset_rel_ptr(w, v, n))
			break;
	}
	if (n == LK_UNLOCKED && (v & LK_WAITERS))
		lk_wake(w);
}

/* Change the only shared owner to the exclusive owner. */
static int
lk_try_upgrade(volatile uintptr_t *w)
{
	uintptr_t v = *w;

	if ((v & LK_SHARED) == 0 || LK_OWNER(v) != LK_ONE)
		return 0;
	return atomic_cmpset_acq_ptr(w, v,
	    (uintptr_t)curthread | (v & LK_WAITERS));
}

static void
lk_downgrade(volatile uintptr_t *w)
{
	uintptr_t v;

	v = atomic_swap_ptr(w, LK_UNLOCKED + LK_ONE);
	if (v & LK_WAITERS)
		lk_wake(w);
}

static void
lk_assert(uintptr_t v, int what, const char *name)
{
	bool xowned = LK_OWNER(v) == (uintptr_t)curthread &&
	    (v & LK_SHARED) == 0;
	bool shared = (v & LK_SHARED) != 0 && LK_OWNER(v) != 0;

	switch (what & ~(SA_NOTRECURSED | SA_RECURSED)) {
	case SA_XLOCKED:
		if (!xowned)
			panic("lock \"%s\" is not exclusively owned", name);
		break;
	case SA_SLOCKED:
		if (!shared)
			panic("lock \"%s\" is not shared", name);
		break;
	case SA_LOCKED:
		if (!xowned && !shared)
			panic("lock \"%s\" is not owned", name);
		break;
	case SA_UNLOCKED:
		if (xowned)
			panic("lock \"%s\" is owned", name);
		break;
	}
}

/* sx(9). */
static void	lock_sx(struct lock_object *, uintptr_t);
static uintptr_t unlock_sx(struct lock_object *);
static int	owner_sx(const struct lock_object *, struct thread **);
static void	assert_sx(const struct lock_object *, int);

struct lock_class lock_class_sx = {
	.lc_name = "sx",
	.lc_flags = LC_SLEEPLOCK | LC_SLEEPABLE | LC_RECURSABLE | LC_UPGRADABLE,
	.lc_assert = assert_sx,
	.lc_lock = lock_sx,
	.lc_owner = owner_sx,
	.lc_unlock = unlock_sx,
};

void
sx_init_flags(struct sx *sx, const char *description, int opts)
{
	int flags = 0;

	if (opts & SX_RECURSE)
		flags |= LO_RECURSABLE;
	if (opts & SX_NEW)
		flags |= LO_NEW;
	lock_init(&sx->lock_object, &lock_class_sx, description, NULL, flags);
	sx->sx_lock = SX_LOCK_UNLOCKED;
}

void
sx_destroy(struct sx *sx)
{

	if (sx->sx_lock != SX_LOCK_UNLOCKED)
		panic("sx_destroy: lock \"%s\" is owned",
		    sx->lock_object.lo_name);
	sx->sx_lock = SX_LOCK_DESTROYED;
	lock_destroy(&sx->lock_object);
}

void
sx_sysinit(const void *arg)
{
	const struct sx_args *sargs = arg;

	sx_init_flags(sargs->sa_sx, sargs->sa_desc, sargs->sa_flags);
}

int
_sx_xlock(struct sx *sx, int opts __unused, const char *file __unused,
    int line __unused)
{

	lk_xlock(&sx->sx_lock, &sx->lock_object);
	return 0;
}

int
_sx_xlock_hard(struct sx *sx, uintptr_t x __unused, int opts __unused
    LOCK_FILE_LINE_ARG_DEF)
{

	lk_xlock(&sx->sx_lock, &sx->lock_object);
	return 0;
}

void
_sx_xunlock(struct sx *sx, const char *file __unused, int line __unused)
{

	lk_xunlock(&sx->sx_lock, &sx->lock_object);
}

void
_sx_xunlock_hard(struct sx *sx, uintptr_t x __unused LOCK_FILE_LINE_ARG_DEF)
{

	lk_xunlock(&sx->sx_lock, &sx->lock_object);
}

int
_sx_slock_int(struct sx *sx, int opts __unused LOCK_FILE_LINE_ARG_DEF)
{

	lk_slock(&sx->sx_lock);
	return 0;
}

int
_sx_slock(struct sx *sx, int opts, const char *file __unused,
    int line __unused)
{

	return _sx_slock_int(sx, opts LOCK_FILE_LINE_ARG);
}

void
_sx_sunlock_int(struct sx *sx LOCK_FILE_LINE_ARG_DEF)
{

	lk_sunlock(&sx->sx_lock);
}

void
_sx_sunlock(struct sx *sx, const char *file __unused, int line __unused)
{

	lk_sunlock(&sx->sx_lock);
}

int
sx_try_xlock_int(struct sx *sx LOCK_FILE_LINE_ARG_DEF)
{

	return lk_try_xlock(&sx->sx_lock, &sx->lock_object);
}

int
sx_try_xlock_(struct sx *sx, const char *file __unused, int line __unused)
{

	return lk_try_xlock(&sx->sx_lock, &sx->lock_object);
}

int
sx_try_slock_int(struct sx *sx LOCK_FILE_LINE_ARG_DEF)
{

	return lk_try_slock(&sx->sx_lock);
}

int
sx_try_slock_(struct sx *sx, const char *file __unused, int line __unused)
{

	return lk_try_slock(&sx->sx_lock);
}

int
sx_try_upgrade_int(struct sx *sx LOCK_FILE_LINE_ARG_DEF)
{

	return lk_try_upgrade(&sx->sx_lock);
}

int
sx_try_upgrade_(struct sx *sx, const char *file __unused, int line __unused)
{

	return lk_try_upgrade(&sx->sx_lock);
}

void
sx_downgrade_int(struct sx *sx LOCK_FILE_LINE_ARG_DEF)
{

	lk_downgrade(&sx->sx_lock);
}

void
sx_downgrade_(struct sx *sx, const char *file __unused, int line __unused)
{

	lk_downgrade(&sx->sx_lock);
}

void
_sx_assert(const struct sx *sx, int what, const char *file __unused,
    int line __unused)
{

	lk_assert(sx->sx_lock, what, sx->lock_object.lo_name);
}

static void
lock_sx(struct lock_object *lock, uintptr_t how)
{
	struct sx *sx = (struct sx *)lock;

	if (how)
		lk_slock(&sx->sx_lock);
	else
		lk_xlock(&sx->sx_lock, lock);
}

static uintptr_t
unlock_sx(struct lock_object *lock)
{
	struct sx *sx = (struct sx *)lock;

	if (sx->sx_lock & SX_LOCK_SHARED) {
		lk_sunlock(&sx->sx_lock);
		return 1;
	}
	lk_xunlock(&sx->sx_lock, lock);
	return 0;
}

static int
owner_sx(const struct lock_object *lock, struct thread **owner)
{
	const struct sx *sx = (const struct sx *)lock;
	uintptr_t v = sx->sx_lock;

	*owner = (v & SX_LOCK_SHARED) ? NULL : (struct thread *)LK_OWNER(v);
	return v != SX_LOCK_UNLOCKED;
}

static void
assert_sx(const struct lock_object *lock, int what)
{

	_sx_assert((const struct sx *)lock, what, NULL, 0);
}

/* rwlock(9). */
#define	rwlock2rw(c)	(__containerof(c, struct rwlock, rw_lock))

static void	lock_rw(struct lock_object *, uintptr_t);
static uintptr_t unlock_rw(struct lock_object *);
static int	owner_rw(const struct lock_object *, struct thread **);
static void	assert_rw(const struct lock_object *, int);

struct lock_class lock_class_rw = {
	.lc_name = "rw",
	.lc_flags = LC_SLEEPLOCK | LC_RECURSABLE | LC_UPGRADABLE,
	.lc_assert = assert_rw,
	.lc_lock = lock_rw,
	.lc_owner = owner_rw,
	.lc_unlock = unlock_rw,
};

void
_rw_init_flags(volatile uintptr_t *c, const char *name, int opts)
{
	struct rwlock *rw = rwlock2rw(c);
	int flags = 0;

	if (opts & RW_RECURSE)
		flags |= LO_RECURSABLE;
	if (opts & RW_NEW)
		flags |= LO_NEW;
	lock_init(&rw->lock_object, &lock_class_rw, name, NULL, flags);
	rw->rw_lock = RW_UNLOCKED;
}

void
_rw_destroy(volatile uintptr_t *c)
{
	struct rwlock *rw = rwlock2rw(c);

	if (rw->rw_lock != RW_UNLOCKED)
		panic("rw_destroy: lock \"%s\" is owned",
		    rw->lock_object.lo_name);
	rw->rw_lock = RW_DESTROYED;
	lock_destroy(&rw->lock_object);
}

void
rw_sysinit(const void *arg)
{
	const struct rw_args *args = arg;

	_rw_init_flags(&((struct rwlock *)args->ra_rw)->rw_lock, args->ra_desc,
	    args->ra_flags);
}

int
_rw_wowned(const volatile uintptr_t *c)
{

	return RW_OWNER(*c) == (uintptr_t)curthread &&
	    (*c & RW_LOCK_READ) == 0;
}

void
_rw_wlock_cookie(volatile uintptr_t *c, const char *file __unused,
    int line __unused)
{

	lk_xlock(c, &rwlock2rw(c)->lock_object);
}

void
__rw_wlock_hard(volatile uintptr_t *c, uintptr_t v __unused
    LOCK_FILE_LINE_ARG_DEF)
{

	lk_xlock(c, &rwlock2rw(c)->lock_object);
}

int
__rw_try_wlock_int(struct rwlock *rw LOCK_FILE_LINE_ARG_DEF)
{

	return lk_try_xlock(&rw->rw_lock, &rw->lock_object);
}

int
__rw_try_wlock(volatile uintptr_t *c, const char *file __unused,
    int line __unused)
{

	return lk_try_xlock(c, &rwlock2rw(c)->lock_object);
}

void
_rw_wunlock_cookie(volatile uintptr_t *c, const char *file __unused,
    int line __unused)
{

	lk_xunlock(c, &rwlock2rw(c)->lock_object);
}

void
__rw_wunlock_hard(volatile uintptr_t *c, uintptr_t v __unused
    LOCK_FILE_LINE_ARG_DEF)
{

	lk_xunlock(c, &rwlock2rw(c)->lock_object);
}

void
__rw_rlock_int(struct rwlock *rw LOCK_FILE_LINE_ARG_DEF)
{

	lk_slock(&rw->rw_lock);
}

void
__rw_rlock(volatile uintptr_t *c, const char *file __unused,
    int line __unused)
{

	lk_slock(c);
}

int
__rw_try_rlock_int(struct rwlock *rw LOCK_FILE_LINE_ARG_DEF)
{

	return lk_try_slock(&rw->rw_lock);
}

int
__rw_try_rlock(volatile uintptr_t *c, const char *file __unused,
    int line __unused)
{

	return lk_try_slock(c);
}

void
_rw_runlock_cookie_int(struct rwlock *rw LOCK_FILE_LINE_ARG_DEF)
{

	lk_sunlock(&rw->rw_lock);
}

void
_rw_runlock_cookie(volatile uintptr_t *c, const char *file __unused,
    int line __unused)
{

	lk_sunlock(c);
}

int
__rw_try_upgrade_int(struct rwlock *rw LOCK_FILE_LINE_ARG_DEF)
{

	return lk_try_upgrade(&rw->rw_lock);
}

int
__rw_try_upgrade(volatile uintptr_t *c, const char *file __unused,
    int line __unused)
{

	return lk_try_upgrade(c);
}

void
__rw_downgrade_int(struct rwlock *rw LOCK_FILE_LINE_ARG_DEF)
{

	lk_downgrade(&rw->rw_lock);
}

void
__rw_downgrade(volatile uintptr_t *c, const char *file __unused,
    int line __unused)
{

	lk_downgrade(c);
}

void
__rw_assert(const volatile uintptr_t *c, int what, const char *file __unused,
    int line __unused)
{

	lk_assert(*c, what, rwlock2rw(c)->lock_object.lo_name);
}

static void
lock_rw(struct lock_object *lock, uintptr_t how)
{
	struct rwlock *rw = (struct rwlock *)lock;

	if (how)
		lk_slock(&rw->rw_lock);
	else
		lk_xlock(&rw->rw_lock, lock);
}

static uintptr_t
unlock_rw(struct lock_object *lock)
{
	struct rwlock *rw = (struct rwlock *)lock;

	if (rw->rw_lock & RW_LOCK_READ) {
		lk_sunlock(&rw->rw_lock);
		return 1;
	}
	lk_xunlock(&rw->rw_lock, lock);
	return 0;
}

static int
owner_rw(const struct lock_object *lock, struct thread **owner)
{
	const struct rwlock *rw = (const struct rwlock *)lock;
	uintptr_t v = rw->rw_lock;

	*owner = (v & RW_LOCK_READ) ? NULL : (struct thread *)RW_OWNER(v);
	return v != RW_UNLOCKED;
}

static void
assert_rw(const struct lock_object *lock, int what)
{

	__rw_assert(&((const struct rwlock *)lock)->rw_lock, what, NULL, 0);
}
