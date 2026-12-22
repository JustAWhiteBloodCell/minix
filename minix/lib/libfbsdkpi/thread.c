/*
 * The threads of libfbsdkpi: kthread(9), the scheduler functions that
 * taskqueue(9) uses, the software interrupts (swi_add) and epoch(9).
 *
 * Each FreeBSD kernel thread is a POSIX thread. The threads have no
 * priority and no CPU binding: the functions for these succeed and have no
 * effect.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/cpuset.h>
#include <sys/epoch.h>
#include <sys/interrupt.h>
#include <sys/eventhandler.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/sched.h>
#include <sys/smp.h>
#include <sys/stdarg.h>
#include <sys/taskqueue.h>
#include <sys/unistd.h>

#include "fbsdkpi_host.h"
#include "shim.h"

static MALLOC_DEFINE(M_KTHREAD, "kthread", "kernel threads");

/* A kernel thread. The struct thread is the first member, thus a pointer
 * to it is a pointer to the kthread.
 */
struct kthread {
	struct thread	kt_td;
	void		(*kt_func)(void *);
	void		*kt_arg;
	int		kt_started;
	int		kt_deferred;	/* it starts when a thread exits */
	struct tq_threads *kt_tq;	/* the taskqueue of the thread */
	STAILQ_ENTRY(kthread) kt_deferred_link;
};

/*
 * The threads of one taskqueue(9). LinuxKPI makes a thread for each unit of
 * max_active of a workqueue (alloc_workqueue()): i915 gives 512 for
 * "i915_flip". A FreeBSD kernel thread is cheap, but here each thread uses
 * a process slot of MINIX-CS (NR_PROCS for all of the system). Linux uses
 * max_active only as a limit of the work items that run at the same time.
 *
 * Thus at most tq_threads_max() threads of a taskqueue run. kthread_add()
 * makes the other threads, but defers them: they do not start. A thread
 * of a taskqueue exits only when taskqueue_free() stops the taskqueue;
 * then it starts one deferred thread, which sees the stopped taskqueue
 * and exits also. Thus taskqueue_free() sees all its threads exit.
 */
struct tq_threads {
	LIST_ENTRY(tq_threads) tq_link;
	void		*tq_arg;	/* the argument of the threads */
	int		tq_running;	/* the threads that started */
	STAILQ_HEAD(, kthread) tq_deferred;
};
static LIST_HEAD(, tq_threads) tq_list = LIST_HEAD_INITIALIZER(tq_list);
static struct mtx tq_lock;
MTX_SYSINIT(tq_lock, &tq_lock, "taskqueue threads", MTX_DEF);

static int kthread_create_td(struct kthread *kt);

#define	TQ_THREADS_MIN	4

static int
tq_threads_max(void)
{

	return (MAX(mp_ncpus, TQ_THREADS_MIN));
}

/*
 * Count a new thread of the taskqueue of 'arg'. Give 1 if the thread must
 * not start yet (deferred).
 */
static int
tq_thread_add(struct kthread *kt, void *arg)
{
	struct tq_threads *tq, *new;
	int deferred;

	new = malloc(sizeof(*new), M_KTHREAD, M_WAITOK | M_ZERO);
	mtx_lock(&tq_lock);
	LIST_FOREACH(tq, &tq_list, tq_link) {
		if (tq->tq_arg == arg)
			break;
	}
	if (tq == NULL) {
		tq = new;
		new = NULL;
		tq->tq_arg = arg;
		STAILQ_INIT(&tq->tq_deferred);
		LIST_INSERT_HEAD(&tq_list, tq, tq_link);
	}
	kt->kt_tq = tq;
	deferred = tq->tq_running >= tq_threads_max();
	if (deferred)
		STAILQ_INSERT_TAIL(&tq->tq_deferred, kt, kt_deferred_link);
	else
		tq->tq_running++;
	kt->kt_deferred = deferred;
	mtx_unlock(&tq_lock);
	free(new, M_KTHREAD);
	return (deferred);
}

/* The thread 'kt' of a taskqueue exits: start a deferred thread. */
static void
tq_thread_exit(struct kthread *kt)
{
	struct tq_threads *tq = kt->kt_tq;
	struct kthread *next;

	if (tq == NULL)
		return;
	mtx_lock(&tq_lock);
	kt->kt_tq = NULL;
	if ((next = STAILQ_FIRST(&tq->tq_deferred)) != NULL) {
		STAILQ_REMOVE_HEAD(&tq->tq_deferred, kt_deferred_link);
		next->kt_deferred = 0;
	} else if (--tq->tq_running == 0) {
		LIST_REMOVE(tq, tq_link);
		free(tq, M_KTHREAD);
	}
	mtx_unlock(&tq_lock);
	if (next != NULL && next->kt_started)
		kthread_create_td(next);
}

/* The lock of the "scheduler state" of all threads (td_lock). */
static struct mtx sched_lock;
MTX_SYSINIT(sched_lock, &sched_lock, "sched lock", MTX_SPIN | MTX_RECURSE);


static void __dead2
kthread_main(void *arg)
{
	struct kthread *kt = arg;

	fbsdkpi_host_set_self(&kt->kt_td);
	kt->kt_func(kt->kt_arg);
	kthread_exit();
}

static int
kthread_create_td(struct kthread *kt)
{
	int error;

	error = fbsdkpi_host_thread_create(kthread_main, kt);
	if (error != 0)
		printf("kthread %s: cannot start a thread (error %d)\n",
		    kt->kt_td.td_name, error);
	return (error);
}

/* Start the thread, or mark it to start when it is no longer deferred. */
static int
kthread_start_td(struct kthread *kt)
{
	int deferred;

	mtx_lock(&tq_lock);
	kt->kt_started = 1;
	deferred = kt->kt_deferred;
	mtx_unlock(&tq_lock);
	if (deferred)
		return (0);
	return (kthread_create_td(kt));
}

static int __printflike(5, 0)
kthread_vadd(void (*func)(void *), void *arg, struct thread **newtdp,
    int flags, const char *fmt, va_list ap)
{
	struct kthread *kt;
	int error;

	kt = malloc(sizeof(*kt), M_KTHREAD, M_WAITOK | M_ZERO);
	if (func == taskqueue_thread_loop)
		(void)tq_thread_add(kt, arg);
	kt->kt_td.td_lock = &sched_lock;
	fbsdkpi_thread_link(&kt->kt_td);
	kt->kt_func = func;
	kt->kt_arg = arg;
	vsnprintf(kt->kt_td.td_name, sizeof(kt->kt_td.td_name), fmt, ap);
	if (newtdp != NULL)
		*newtdp = &kt->kt_td;
	if ((flags & RFSTOPPED) != 0)
		return (0);
	error = kthread_start_td(kt);
	if (error != 0 && newtdp != NULL)
		*newtdp = NULL;
	return (error);
}

int
kthread_add(void (*func)(void *), void *arg, struct proc *p __unused,
    struct thread **newtdp, int flags, int pages __unused,
    const char *fmt, ...)
{
	va_list ap;
	int error;

	va_start(ap, fmt);
	error = kthread_vadd(func, arg, newtdp, flags, fmt, ap);
	va_end(ap);
	return (error);
}

int
kproc_kthread_add(void (*func)(void *), void *arg, struct proc **procptr,
    struct thread **tdptr, int flags, int pages __unused,
    const char *procname __unused, const char *fmt, ...)
{
	va_list ap;
	int error;

	if (procptr != NULL)
		*procptr = curthread->td_proc;
	va_start(ap, fmt);
	error = kthread_vadd(func, arg, tdptr, flags, fmt, ap);
	va_end(ap);
	return (error);
}

EVENTHANDLER_LIST_DEFINE(thread_dtor);

/* The struct thread stays: other threads can keep a pointer to it, for
 * example taskqueue(9) in tq_threads.
 */
void
kthread_exit(void)
{

	EVENTHANDLER_DIRECT_INVOKE(thread_dtor, curthread);
	tq_thread_exit((struct kthread *)curthread);
	fbsdkpi_thread_unlink(curthread);
	fbsdkpi_host_thread_exit();
}

/* Start a thread made with RFSTOPPED. Without SRQ_HOLDTD the function
 * releases the thread lock, as in FreeBSD.
 */
void
sched_add(struct thread *td, int flags)
{
	struct kthread *kt = (struct kthread *)td;

	if (!kt->kt_started)
		kthread_start_td(kt);
	if ((flags & SRQ_HOLDTD) == 0)
		thread_unlock(td);
}

void
sched_prio(struct thread *td __unused, u_char prio __unused)
{
}

void
thread_lock_flags_(struct thread *td, int opts __unused,
    const char *file __unused, int line __unused)
{

	if (td->td_lock == NULL)
		td->td_lock = &sched_lock;
	mtx_lock_spin(td->td_lock);
}

int
cpuset_setthread(lwpid_t id __unused, cpuset_t *mask __unused)
{

	return (0);
}

int
msleep_spin_sbt(const void *chan, struct mtx *mtx, const char *wmesg,
    sbintime_t sbt, sbintime_t pr, int flags)
{

	return (_sleep(chan, &mtx->lock_object, 0, wmesg, sbt, pr, flags));
}

/*
 * Software interrupts. Each one has a thread that runs the handler after
 * swi_sched().
 */
struct swi {
	driver_intr_t	*swi_handler;
	void		*swi_arg;
	struct mtx	swi_lock;
	int		swi_pending;
	const char	*swi_name;
};

static void __dead2
swi_thread(void *arg)
{
	struct swi *swi = arg;

	mtx_lock(&swi->swi_lock);
	for (;;) {
		while (!swi->swi_pending)
			msleep(swi, &swi->swi_lock, 0, "swi", 0);
		swi->swi_pending = 0;
		mtx_unlock(&swi->swi_lock);
		swi->swi_handler(swi->swi_arg);
		mtx_lock(&swi->swi_lock);
	}
}

int
swi_add(struct intr_event **eventp, const char *name, driver_intr_t handler,
    void *arg, int pri __unused, enum intr_type flags __unused,
    void **cookiep)
{
	struct swi *swi;
	int error;

	swi = malloc(sizeof(*swi), M_KTHREAD, M_WAITOK | M_ZERO);
	swi->swi_handler = handler;
	swi->swi_arg = arg;
	swi->swi_name = name;
	mtx_init(&swi->swi_lock, "swi", NULL, MTX_DEF);
	error = kthread_add(swi_thread, swi, NULL, NULL, 0, 0, "swi %s",
	    name);
	if (error != 0) {
		mtx_destroy(&swi->swi_lock);
		free(swi, M_KTHREAD);
		return (error);
	}
	/* The shim has no interrupt events: callers get a zeroed one. */
	if (eventp != NULL && *eventp == NULL)
		*eventp = malloc(sizeof(**eventp), M_KTHREAD,
		    M_WAITOK | M_ZERO);
	if (cookiep != NULL)
		*cookiep = swi;
	return (0);
}

void
swi_sched(void *cookie, int flags __unused)
{
	struct swi *swi = cookie;

	mtx_lock(&swi->swi_lock);
	swi->swi_pending = 1;
	wakeup(swi);
	mtx_unlock(&swi->swi_lock);
}

/*
 * epoch(9). The shim has no epochs: a section does nothing, and
 * epoch_wait() returns at once. Code that frees memory after
 * epoch_wait() is not safe with the shim yet.
 */
epoch_t net_epoch_preempt;

void
_epoch_enter_preempt(epoch_t epoch __unused, epoch_tracker_t et __unused)
{
}

void
_epoch_exit_preempt(epoch_t epoch __unused, epoch_tracker_t et __unused)
{
}

/* kern_yield(9) and mi_switch(9): give the CPU to another thread. */
void
kern_yield(int prio __unused)
{

	fbsdkpi_host_yield();
}

void
sched_relinquish(struct thread *td __unused)
{

	fbsdkpi_host_yield();
}

/* The caller holds the thread lock; mi_switch() releases it, as in FreeBSD. */
void
mi_switch(int flags __unused)
{

	thread_unlock(curthread);
	fbsdkpi_host_yield();
}
