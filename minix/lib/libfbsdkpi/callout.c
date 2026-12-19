/*
 * callout(9) of libfbsdkpi.
 *
 * One thread runs the callouts of the process. The pending callouts are in
 * a list in the order of their time. The rules for a callout that runs
 * are those of kern_timeout.c of FreeBSD:
 *
 * - The thread takes the lock of the callout (c_lock) before the function.
 *   If a different thread that holds this lock stops or resets the
 *   callout before that, the function does not run ("cancel").
 * - callout_drain() waits until the function returns.
 * - _callout_stop_safe() gives 1 if it stopped the callout, 0 if the
 *   callout runs and it could not stop it, and -1 if the callout was not
 *   pending.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/callout.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/queue.h>

static struct mtx callout_lock;
MTX_SYSINIT(callout_lock, &callout_lock, "callout", MTX_DEF);

static TAILQ_HEAD(, callout) callout_list =
    TAILQ_HEAD_INITIALIZER(callout_list);
static struct callout *callout_curr;	/* the callout that runs */
static bool callout_cancel;		/* do not run callout_curr */
static bool callout_draining;		/* a thread waits for callout_curr */
static bool callout_thread_started;

static void callout_thread(void *) __dead2;

/* The caller holds the lock of the callout. */
static bool
callout_lock_owned(struct callout *c)
{
	struct thread *owner;

	if (c->c_lock == NULL)
		return (false);
	return (LOCK_CLASS(c->c_lock)->lc_owner(c->c_lock, &owner) != 0 &&
	    owner == curthread);
}

static void
callout_remove(struct callout *c)
{

	TAILQ_REMOVE(&callout_list, c, c_links.tqe);
	c->c_iflags &= ~CALLOUT_PENDING;
	c->c_flags &= ~CALLOUT_ACTIVE;
}

void
callout_init(struct callout *c, int mpsafe)
{

	bzero(c, sizeof(*c));
	if (mpsafe) {
		c->c_lock = NULL;
		c->c_iflags = CALLOUT_RETURNUNLOCKED;
	} else
		c->c_lock = &Giant.lock_object;
}

void
_callout_init_lock(struct callout *c, struct lock_object *lock, int flags)
{

	bzero(c, sizeof(*c));
	c->c_lock = lock;
	c->c_iflags = flags & (CALLOUT_RETURNUNLOCKED | CALLOUT_SHAREDLOCK);
}

int
callout_reset_sbt_on(struct callout *c, sbintime_t sbt, sbintime_t prec,
    callout_func_t *func, void *arg, int cpu __unused, int flags)
{
	struct callout *next;
	int cancelled = 0;

	if ((flags & C_ABSOLUTE) == 0)
		sbt += sbinuptime();
	mtx_lock(&callout_lock);
	if (!callout_thread_started) {
		callout_thread_started = true;
		if (kthread_add(callout_thread, NULL, NULL, NULL, 0, 0,
		    "callout") != 0)
			panic("callout: cannot start the callout thread");
	}
	if (callout_curr == c) {
		if (c->c_lock != NULL && !callout_cancel)
			cancelled = callout_cancel = true;
		if (callout_draining) {
			mtx_unlock(&callout_lock);
			return (cancelled);
		}
	}
	if (c->c_iflags & CALLOUT_PENDING) {
		callout_remove(c);
		cancelled = 1;
	}
	c->c_time = sbt;
	c->c_precision = prec;
	c->c_func = func;
	c->c_arg = arg;
	c->c_iflags |= CALLOUT_PENDING;
	c->c_flags |= CALLOUT_ACTIVE;
	TAILQ_FOREACH(next, &callout_list, c_links.tqe)
		if (next->c_time > sbt)
			break;
	if (next != NULL)
		TAILQ_INSERT_BEFORE(next, c, c_links.tqe);
	else
		TAILQ_INSERT_TAIL(&callout_list, c, c_links.tqe);
	/* The thread sleeps until the first callout of the list. */
	if (TAILQ_FIRST(&callout_list) == c)
		wakeup(&callout_list);
	mtx_unlock(&callout_lock);
	return (cancelled);
}

int
callout_schedule_on(struct callout *c, int to_ticks, int cpu)
{

	return (callout_reset_on(c, to_ticks, c->c_func, c->c_arg, cpu));
}

int
callout_schedule(struct callout *c, int to_ticks)
{

	return (callout_schedule_on(c, to_ticks, c->c_cpu));
}

int
_callout_stop_safe(struct callout *c, int flags)
{
	bool use_lock;
	int cancelled;

	use_lock = (flags & CS_DRAIN) == 0 && callout_lock_owned(c);
	mtx_lock(&callout_lock);
	if ((flags & CS_DRAIN) != 0) {
		while (callout_curr == c) {
			callout_draining = true;
			msleep(&callout_curr, &callout_lock, 0, "codrain", 0);
		}
	}
	if (callout_curr == c) {
		c->c_flags &= ~CALLOUT_ACTIVE;
		if (use_lock && !callout_cancel) {
			callout_cancel = true;
			mtx_unlock(&callout_lock);
			return (1);
		}
		cancelled = 0;
	} else
		cancelled = 1;
	if ((c->c_iflags & CALLOUT_PENDING) == 0) {
		c->c_flags &= ~CALLOUT_ACTIVE;
		if (callout_curr != c)
			cancelled = -1;
		mtx_unlock(&callout_lock);
		return (cancelled);
	}
	callout_remove(c);
	mtx_unlock(&callout_lock);
	return (cancelled);
}

static void __dead2
callout_thread(void *arg __unused)
{
	struct lock_class *class;
	struct lock_object *lock;
	callout_func_t *func;
	struct callout *c;
	sbintime_t now;
	void *carg;
	int iflags;

	mtx_lock(&callout_lock);
	for (;;) {
		c = TAILQ_FIRST(&callout_list);
		if (c == NULL) {
			msleep(&callout_list, &callout_lock, 0, "callout", 0);
			continue;
		}
		now = sbinuptime();
		if (c->c_time > now) {
			msleep_sbt(&callout_list, &callout_lock, 0, "callout",
			    c->c_time - now, 0, 0);
			continue;
		}
		TAILQ_REMOVE(&callout_list, c, c_links.tqe);
		c->c_iflags &= ~CALLOUT_PENDING;
		callout_curr = c;
		callout_cancel = false;
		func = c->c_func;
		carg = c->c_arg;
		lock = c->c_lock;
		iflags = c->c_iflags;
		class = NULL;
		if (lock != NULL) {
			class = LOCK_CLASS(lock);
			mtx_unlock(&callout_lock);
			class->lc_lock(lock,
			    (iflags & CALLOUT_SHAREDLOCK) ? 0 : 1);
			mtx_lock(&callout_lock);
			if (callout_cancel) {
				class->lc_unlock(lock);
				goto done;
			}
		}
		mtx_unlock(&callout_lock);
		/* The function can free or reset the callout: c is not used
		 * after the call.
		 */
		func(carg);
		if (lock != NULL && (iflags & CALLOUT_RETURNUNLOCKED) == 0)
			class->lc_unlock(lock);
		mtx_lock(&callout_lock);
done:
		callout_curr = NULL;
		if (callout_draining) {
			callout_draining = false;
			wakeup(&callout_curr);
		}
	}
}
