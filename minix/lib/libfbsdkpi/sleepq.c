/*
 * Sleep queues, sleep(9) and condvar(9) of libfbsdkpi.
 *
 * Sleep queues (sys/sleepqueue.h): a wait channel has a queue of threads
 * in one of SQ_CHAINS chains. The lock of a chain is the wait queue of
 * the host part for the address of the chain (FBSDKPI_WQ_SLEEP). A thread
 * on a queue has td_wchan set; sleepq_signal() and sleepq_broadcast()
 * remove threads from the queue, clear td_wchan and wake up the threads
 * of the chain. A thread that wakes up and still has td_wchan set waits
 * again, thus a thread returns from a wait only when another thread
 * removed it from the queue, or at its time limit.
 *
 * sleep(9), wakeup(9) and condvar(9) use the sleep queues, as in FreeBSD.
 * cv_waiters of a condition variable is not used.
 *
 * The threads of a process get no signals. An interruptible sleep
 * (PCATCH, cv_wait_sig(), sleepq_wait_sig()) also ends with EINTR when
 * the thread is interrupted: the character driver interrupts a worker when
 * VFS cancels its request (fbsdkpi_thread_interrupt()). The TDA_SIG bit of
 * td_ast tells that the thread is interrupted.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/condvar.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/queue.h>
#include <sys/sleepqueue.h>
#include <sys/time.h>

#include "fbsdkpi_host.h"
#include "shim.h"

#define SQ_CHAINS	64		/* a power of 2 */

struct sq_chain {
	TAILQ_HEAD(, thread) threads;	/* the threads on all queues */
};

static struct sq_chain sq_chains[SQ_CHAINS];

static struct sq_chain *
sq_chain(const void *wchan)
{
	uintptr_t a = (uintptr_t)wchan;

	a ^= a >> 6;
	a ^= a >> 12;
	return &sq_chains[a & (SQ_CHAINS - 1)];
}

/* The chains are ready before the SYSINIT functions run. */
static void __attribute__((__constructor__))
sq_chains_init(void)
{
	int i;

	for (i = 0; i < SQ_CHAINS; i++)
		TAILQ_INIT(&sq_chains[i].threads);
}

static long long
sbt_to_ns(sbintime_t sbt)
{

	return ((long long)(sbt >> 32) * 1000000000LL +
	    (long long)(((sbt & 0xffffffffLL) * 1000000000LL) >> 32));
}

void
sleepq_lock(const void *wchan)
{

	fbsdkpi_host_wq_lock(FBSDKPI_WQ_SLEEP, sq_chain(wchan));
}

void
sleepq_release(const void *wchan)
{

	fbsdkpi_host_wq_unlock(FBSDKPI_WQ_SLEEP, sq_chain(wchan));
}

/* The chain of wchan is locked. */
void
sleepq_add(const void *wchan, struct lock_object *lock __unused,
    const char *wmesg, int flags, int queue)
{
	struct thread *td = curthread;

	td->td_wchan = wchan;
	td->td_wmesg = wmesg;
	td->td_sqqueue = queue;
	td->td_sleeptimo = 0;
	td->td_intrval = 0;
	TAILQ_INSERT_TAIL(&sq_chain(wchan)->threads, td, td_slpq);
}

/* The time limit of the next wait of the thread, relative to now. */
void
sleepq_set_timeout_sbt(const void *wchan __unused, sbintime_t sbt,
    sbintime_t pr __unused, int flags)
{
	struct thread *td = curthread;

	if ((flags & C_ABSOLUTE) == 0)
		sbt += sbinuptime();
	td->td_sleeptimo = sbt;
}

static void
sq_remove(struct sq_chain *sc, struct thread *td)
{

	TAILQ_REMOVE(&sc->threads, td, td_slpq);
	td->td_wchan = NULL;
}

/*
 * Wait until another thread removes the thread from the queue, or until
 * the time limit. Release the chain. Give EWOULDBLOCK at the time limit.
 * An interruptible wait ('intr') ends with EINTR when the thread is
 * interrupted.
 */
static int
sq_wait(const void *wchan, bool intr)
{
	struct sq_chain *sc = sq_chain(wchan);
	struct thread *td = curthread;
	long long ns;
	int error = 0;

	if (td->td_critnest != 0)
		panic("sleep on \"%s\" in a critical section", td->td_wmesg);
	TD_SET_SLEEPING(td);
	while (td->td_wchan != NULL) {
		if (intr && td_ast_pending(td, TDA_SIG)) {
			sq_remove(sc, td);
			error = EINTR;
			break;
		}
		ns = 0;
		if (td->td_sleeptimo != 0) {
			ns = sbt_to_ns(td->td_sleeptimo - sbinuptime());
			if (ns <= 0) {
				sq_remove(sc, td);
				error = EWOULDBLOCK;
				break;
			}
		}
		fbsdkpi_host_wq_wait(FBSDKPI_WQ_SLEEP, sc, ns);
	}
	TD_CLR_SLEEPING(td);
	td->td_sleeptimo = 0;
	if (error == 0)
		error = td->td_intrval;
	sleepq_release(wchan);
	return error;
}

void
sleepq_wait(const void *wchan, int pri __unused)
{

	(void)sq_wait(wchan, false);
}

int
sleepq_wait_sig(const void *wchan, int pri __unused)
{

	return sq_wait(wchan, true);
}

int
sleepq_timedwait(const void *wchan, int pri __unused)
{

	return sq_wait(wchan, false);
}

int
sleepq_timedwait_sig(const void *wchan, int pri __unused)
{

	return sq_wait(wchan, true);
}

/* Interrupt the interruptible sleeps of td, until uninterrupt. */
void
fbsdkpi_thread_interrupt(struct thread *td)
{
	const void *wchan;

	atomic_set_int((volatile u_int *)&td->td_ast, TDAI(TDA_SIG));
	while ((wchan = td->td_wchan) != NULL) {
		sleepq_lock(wchan);
		if (td->td_wchan == wchan) {
			fbsdkpi_host_wq_wake(FBSDKPI_WQ_SLEEP,
			    sq_chain(wchan));
			sleepq_release(wchan);
			break;
		}
		sleepq_release(wchan);
	}
}

void
fbsdkpi_thread_uninterrupt(struct thread *td)
{

	atomic_clear_int((volatile u_int *)&td->td_ast, TDAI(TDA_SIG));
}

/* Remove one thread (the first) or all threads of a queue of wchan. */
static int
sq_wake(const void *wchan, int queue, bool all)
{
	struct sq_chain *sc = sq_chain(wchan);
	struct thread *td, *next;
	int n = 0;

	TAILQ_FOREACH_SAFE(td, &sc->threads, td_slpq, next) {
		if (td->td_wchan != wchan || td->td_sqqueue != queue)
			continue;
		sq_remove(sc, td);
		n++;
		if (!all)
			break;
	}
	if (n != 0)
		fbsdkpi_host_wq_wake(FBSDKPI_WQ_SLEEP, sc);
	return n;
}

/* The chain of wchan is locked. */
void
sleepq_signal(const void *wchan, int flags __unused, int pri __unused,
    int queue)
{

	(void)sq_wake(wchan, queue, false);
}

void
sleepq_broadcast(const void *wchan, int flags __unused, int pri __unused,
    int queue)
{

	(void)sq_wake(wchan, queue, true);
}

/* Remove td from the queue of wchan, if it is there. */
void
sleepq_remove(struct thread *td, const void *wchan)
{
	struct sq_chain *sc = sq_chain(wchan);

	sleepq_lock(wchan);
	if (td->td_wchan == wchan) {
		sq_remove(sc, td);
		fbsdkpi_host_wq_wake(FBSDKPI_WQ_SLEEP, sc);
	}
	sleepq_release(wchan);
}

/*
 * Stop the sleep of td with the error intrval. The chain of the wait
 * channel of td is locked.
 */
void
sleepq_abort(struct thread *td, int intrval)
{
	struct sq_chain *sc;

	if (td->td_wchan == NULL)
		return;
	sc = sq_chain(td->td_wchan);
	td->td_intrval = intrval;
	sq_remove(sc, td);
	fbsdkpi_host_wq_wake(FBSDKPI_WQ_SLEEP, sc);
}

/* The number of threads on a queue of wchan. The chain is locked. */
u_int
sleepq_sleepcnt(const void *wchan, int queue)
{
	struct thread *td;
	u_int n = 0;

	TAILQ_FOREACH(td, &sq_chain(wchan)->threads, td_slpq)
		if (td->td_wchan == wchan && td->td_sqqueue == queue)
			n++;
	return (n);
}

int
sleepq_type(const void *wchan __unused)
{

	return SLEEPQ_SLEEP;
}

/* sleep(9). */
int
_sleep(const void *chan, struct lock_object *lock, int pri,
    const char *wmesg, sbintime_t sbt, sbintime_t pr, int flags)
{
	struct lock_class *class = NULL;
	uintptr_t how = 0;
	int error;

	sleepq_lock(chan);
	sleepq_add(chan, lock, wmesg, SLEEPQ_SLEEP, 0);
	if (sbt != 0)
		sleepq_set_timeout_sbt(chan, sbt, pr, flags);
	if (lock != NULL) {
		class = LOCK_CLASS(lock);
		how = class->lc_unlock(lock);
	}
	error = sq_wait(chan, (pri & PCATCH) != 0);
	if (lock != NULL && (pri & PDROP) == 0)
		class->lc_lock(lock, how);
	return error;
}

/* pause(9): a sleep on a channel that no thread wakes up. */
static char pause_wchan;

int
pause_sbt(const char *wmesg, sbintime_t sbt, sbintime_t pr, int flags)
{

	if (sbt == 0)
		sbt = 1;
	return _sleep(&pause_wchan, NULL, 0, wmesg, sbt, pr, flags);
}

void
wakeup(const void *chan)
{

	sleepq_lock(chan);
	sleepq_broadcast(chan, SLEEPQ_SLEEP, 0, 0);
	sleepq_release(chan);
}

void
wakeup_one(const void *chan)
{

	sleepq_lock(chan);
	sleepq_signal(chan, SLEEPQ_SLEEP, 0, 0);
	sleepq_release(chan);
}

void
wakeup_any(const void *chan)
{

	wakeup_one(chan);
}

/* condvar(9): the wait channel is the condition variable. */
void
cv_init(struct cv *cvp, const char *desc)
{

	cvp->cv_description = desc;
	cvp->cv_waiters = 0;
}

void
cv_destroy(struct cv *cvp __unused)
{
}

static int
cv_sleep(struct cv *cvp, struct lock_object *lock, sbintime_t sbt,
    sbintime_t pr, int flags, bool unlock, bool intr)
{
	struct lock_class *class;
	uintptr_t how;
	int error;

	class = LOCK_CLASS(lock);
	sleepq_lock(cvp);
	sleepq_add(cvp, lock, cvp->cv_description, SLEEPQ_CONDVAR, 0);
	if (sbt != 0)
		sleepq_set_timeout_sbt(cvp, sbt, pr, flags);
	how = class->lc_unlock(lock);
	error = sq_wait(cvp, intr);
	if (!unlock)
		class->lc_lock(lock, how);
	return error;
}

void
_cv_wait(struct cv *cvp, struct lock_object *lock)
{

	(void)cv_sleep(cvp, lock, 0, 0, 0, false, false);
}

void
_cv_wait_unlock(struct cv *cvp, struct lock_object *lock)
{

	(void)cv_sleep(cvp, lock, 0, 0, 0, true, false);
}

int
_cv_wait_sig(struct cv *cvp, struct lock_object *lock)
{

	return cv_sleep(cvp, lock, 0, 0, 0, false, true);
}

int
_cv_wait_sig_unlock(struct cv *cvp, struct lock_object *lock)
{

	return cv_sleep(cvp, lock, 0, 0, 0, true, true);
}

int
_cv_timedwait_sbt(struct cv *cvp, struct lock_object *lock, sbintime_t sbt,
    sbintime_t pr, int flags)
{

	return cv_sleep(cvp, lock, sbt == 0 ? 1 : sbt, pr, flags, false,
	    false);
}

int
_cv_timedwait_sig_sbt(struct cv *cvp, struct lock_object *lock,
    sbintime_t sbt, sbintime_t pr, int flags)
{

	return cv_sleep(cvp, lock, sbt == 0 ? 1 : sbt, pr, flags, false,
	    true);
}

void
cv_signal(struct cv *cvp)
{

	sleepq_lock(cvp);
	(void)sq_wake(cvp, 0, false);
	sleepq_release(cvp);
}

void
cv_broadcastpri(struct cv *cvp, int pri __unused)
{

	sleepq_lock(cvp);
	(void)sq_wake(cvp, 0, true);
	sleepq_release(cvp);
}
