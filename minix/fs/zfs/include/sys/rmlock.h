/*
 * The read-mostly locks of FreeBSD, rmlock(9) and rms(9), as other locks of
 * the shim. The FreeBSD code has data for each CPU and stops the preemption
 * while it changes them. A thread of a service cannot do that.
 */
#ifndef ZFS_MINIX_SYS_RMLOCK_H
#define ZFS_MINIX_SYS_RMLOCK_H

#include <sys/_rmlock.h>
#include <sys/param.h>
#include <sys/lock.h>
#include <sys/rwlock.h>
#include <sys/sx.h>

/* rmlock(9): a rwlock(9). */
struct zfs_rmlock {
	struct rwlock	rw;
};
#define rmlock			zfs_rmlock

#define rm_init(rm, name)	rw_init(&(rm)->rw, name)
#define rm_destroy(rm)		rw_destroy(&(rm)->rw)
#define rm_wlock(rm)		rw_wlock(&(rm)->rw)
#define rm_wunlock(rm)		rw_wunlock(&(rm)->rw)
#define rm_rlock(rm, tracker)	((void)(tracker), rw_rlock(&(rm)->rw))
#define rm_runlock(rm, tracker)	((void)(tracker), rw_runlock(&(rm)->rw))

/* rms(9): an sx(9). Its owner can sleep. */
struct zfs_rmslock {
	struct sx	sx;
};
#define rmslock			zfs_rmslock

#define rms_init(rms, name)	sx_init(&(rms)->sx, name)
#define rms_destroy(rms)	sx_destroy(&(rms)->sx)
#define rms_rlock(rms)		sx_slock(&(rms)->sx)
#define rms_try_rlock(rms)	sx_try_slock(&(rms)->sx)
#define rms_runlock(rms)	sx_sunlock(&(rms)->sx)
#define rms_wlock(rms)		sx_xlock(&(rms)->sx)
#define rms_wunlock(rms)	sx_xunlock(&(rms)->sx)
#define rms_unlock(rms)		sx_unlock(&(rms)->sx)
#define rms_wowned(rms)		sx_xlocked(&(rms)->sx)

/* As in FreeBSD: any reader is sufficient. */
static inline int
rms_rowned(const struct zfs_rmslock *rms)
{
	uintptr_t x = rms->sx.sx_lock;

	return ((x & SX_LOCK_SHARED) != 0 && SX_SHARERS(x) != 0);
}

static inline int
rms_owned_any(const struct zfs_rmslock *rms)
{

	return (rms_wowned(rms) || rms_rowned(rms));
}

#endif /* !ZFS_MINIX_SYS_RMLOCK_H */
