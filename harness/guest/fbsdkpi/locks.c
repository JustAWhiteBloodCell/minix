/*
 * Check the locks and the sleep queues of the FreeBSD driver shim
 * (libfbsdkpi) that LinuxKPI uses: sx(9), rwlock(9), condvar(9), the sleep
 * queues of sys/sleepqueue.h, and wakeup_one(9). A Linux mutex is an sx
 * lock, and a Linux wait queue uses the sleep queues.
 *
 * Recursion: lock_init() of the shim kept only the class flags
 * (LO_CLASSFLAGS) of the lock, thus a lock made with MTX_RECURSE or
 * SX_RECURSE did not get LO_RECURSABLE, and the second lock by its owner
 * stopped the program (panic). The check examines LO_RECURSABLE first.
 *
 * Destruction by the owner: FreeBSD lets the owner of a mutex destroy it
 * (taskqueue_free() and thus the LinuxKPI destroy_workqueue() do). The
 * shim stopped the program with a panic. The check destroys a held sleep
 * mutex and a held spin mutex, and examines the critical section after
 * the spin mutex.
 *
 * Thread state: a thread had the state TDS_RUNNING until its first sleep in
 * a sleep queue. lockmgr(9) waits in a loop, and does not sleep, for an owner
 * with this state. The owner of a vnode lock of ZFS waited for VM, and the
 * loop kept the CPU from it: a test of 20 s did not end in 400 s. The check
 * examines the state of a new thread.
 *
 * The program is FreeBSD kernel code. Compile it with the flags of
 * FreeBSD code (FBSDKPI_CC in harness/mxh/suites.py) and link it with
 * -lfbsdkpi -lpthread.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/condvar.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/rwlock.h>
#include <sys/sleepqueue.h>
#include <sys/sx.h>

#include <machine/atomic.h>

#include <fbsdkpi.h>

#define NTHREADS	4
#define NLOOPS		2000

static int failures;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf("\n");						\
		failures++;						\
	}								\
} while (0)

static struct mtx done_mtx;
static int done;

static void
thread_done(void)
{

	mtx_lock(&done_mtx);
	done++;
	wakeup(&done);
	mtx_unlock(&done_mtx);
	kthread_exit();
}

/* Start n threads and wait until they end. */
static void
run_threads(void (*func)(void *), int n, const char *name)
{
	int error, i;

	done = 0;
	for (i = 0; i < n; i++) {
		error = kthread_add(func, (void *)(intptr_t)i, NULL, NULL, 0, 0,
		    "%s%d", name, i);
		CHECK(error == 0, "%s: kthread_add gives %d", name, error);
	}
	mtx_lock(&done_mtx);
	while (done < n)
		if (msleep(&done, &done_mtx, 0, "done", 30 * hz) != 0)
			break;
	CHECK(done == n, "%s: %d of %d threads ended", name, done, n);
	mtx_unlock(&done_mtx);
}

/*
 * A counter that the threads change with a read, a yield and a write: a
 * lock that does not exclude the other threads loses changes.
 */
static volatile int counter;

static void
add_one(void)
{
	int v;

	v = counter;
	if ((v & 15) == 0)
		kern_yield(PRI_USER);
	counter = v + 1;
}

static struct sx test_sx;

static void
sx_thread(void *arg)
{
	int i;

	for (i = 0; i < NLOOPS; i++) {
		sx_xlock(&test_sx);
		add_one();
		sx_xunlock(&test_sx);
	}
	thread_done();
}

/* Shared owners: all readers have the lock at the same time. */
static volatile u_int readers_in;
static volatile u_int readers_together;

static void
sx_reader(void *arg)
{
	int n;

	sx_slock(&test_sx);
	atomic_add_int(&readers_in, 1);
	for (n = 0; n < 500 && readers_in < NTHREADS; n++)
		pause("rdwait", 1);
	if (readers_in == NTHREADS)
		atomic_add_int(&readers_together, 1);
	sx_sunlock(&test_sx);
	thread_done();
}

static void
check_sx(void)
{
	struct sx rsx;

	sx_init(&test_sx, "test sx");
	counter = 0;
	run_threads(sx_thread, NTHREADS, "sx");
	CHECK(counter == NTHREADS * NLOOPS,
	    "sx: the counter is %d, not %d", counter, NTHREADS * NLOOPS);

	readers_in = 0;
	readers_together = 0;
	run_threads(sx_reader, NTHREADS, "sxr");
	CHECK(readers_together == NTHREADS,
	    "sx: %d of %d readers had the shared lock together",
	    readers_together, NTHREADS);

	/* Shared, upgrade, downgrade. */
	sx_slock(&test_sx);
	CHECK(!sx_try_xlock(&test_sx), "sx: sx_try_xlock of a shared lock");
	CHECK(sx_try_upgrade(&test_sx), "sx: sx_try_upgrade fails");
	CHECK(sx_xlocked(&test_sx), "sx: not exclusive after the upgrade");
	sx_downgrade(&test_sx);
	CHECK(!sx_xlocked(&test_sx), "sx: exclusive after the downgrade");
	CHECK(sx_try_slock(&test_sx), "sx: sx_try_slock of a shared lock");
	sx_sunlock(&test_sx);
	sx_sunlock(&test_sx);
	CHECK(sx_try_xlock(&test_sx), "sx: sx_try_xlock of a free lock");
	sx_xunlock(&test_sx);

	/* Recursion. */
	sx_init_flags(&rsx, "recursive sx", SX_RECURSE);
	CHECK(rsx.lock_object.lo_flags & LO_RECURSABLE,
	    "sx: SX_RECURSE does not give LO_RECURSABLE");
	if ((rsx.lock_object.lo_flags & LO_RECURSABLE) == 0)
		return;
	sx_xlock(&rsx);
	sx_xlock(&rsx);
	CHECK(sx_xlocked(&rsx), "sx: not owned after the second lock");
	sx_xunlock(&rsx);
	CHECK(sx_xlocked(&rsx), "sx: not owned after one unlock of two");
	sx_xunlock(&rsx);
	CHECK(!sx_xlocked(&rsx), "sx: owned after the last unlock");
	sx_destroy(&rsx);
}

static void
check_mtx_recurse(void)
{
	struct mtx m;

	mtx_init(&m, "recursive mtx", NULL, MTX_DEF | MTX_RECURSE);
	CHECK(m.lock_object.lo_flags & LO_RECURSABLE,
	    "mtx: MTX_RECURSE does not give LO_RECURSABLE");
	if ((m.lock_object.lo_flags & LO_RECURSABLE) == 0)
		return;
	mtx_lock(&m);
	mtx_lock(&m);
	CHECK(mtx_recursed(&m), "mtx: not recursed after the second lock");
	mtx_unlock(&m);
	CHECK(mtx_owned(&m) && !mtx_recursed(&m),
	    "mtx: wrong state after one unlock of two");
	mtx_unlock(&m);
	CHECK(!mtx_owned(&m), "mtx: owned after the last unlock");
	mtx_destroy(&m);
}

static struct rwlock test_rw;
static volatile int pair_a, pair_b;
static volatile u_int rw_torn;

/* Writers change two values; readers see the two values the same. */
static void
rw_thread(void *arg)
{
	int i, a, b;

	for (i = 0; i < NLOOPS; i++) {
		if ((intptr_t)arg & 1) {
			rw_rlock(&test_rw);
			a = pair_a;
			if ((i & 15) == 0)
				kern_yield(PRI_USER);
			b = pair_b;
			if (a != b)
				atomic_add_int(&rw_torn, 1);
			rw_runlock(&test_rw);
		} else {
			rw_wlock(&test_rw);
			pair_a++;
			if ((i & 15) == 0)
				kern_yield(PRI_USER);
			pair_b++;
			rw_wunlock(&test_rw);
		}
	}
	thread_done();
}

static void
check_rw(void)
{

	rw_init(&test_rw, "test rw");
	pair_a = pair_b = 0;
	rw_torn = 0;
	run_threads(rw_thread, NTHREADS, "rw");
	CHECK(rw_torn == 0, "rw: readers saw %d changes in progress",
	    rw_torn);
	CHECK(pair_a == NTHREADS / 2 * NLOOPS,
	    "rw: the writers made %d changes, not %d", pair_a,
	    NTHREADS / 2 * NLOOPS);
	rw_wlock(&test_rw);
	CHECK(rw_wowned(&test_rw), "rw: rw_wowned is false");
	rw_wunlock(&test_rw);
	rw_destroy(&test_rw);
}

/* condvar(9): producer and consumers, with a mutex and with an sx lock. */
#define NITEMS		1000

static struct mtx q_mtx;
static struct sx q_sx;
static struct cv q_cv;
static int q_items, q_taken, q_sum, q_use_sx;

static void
q_lock(void)
{

	if (q_use_sx)
		sx_xlock(&q_sx);
	else
		mtx_lock(&q_mtx);
}

static void
q_unlock(void)
{

	if (q_use_sx)
		sx_xunlock(&q_sx);
	else
		mtx_unlock(&q_mtx);
}

static void
q_wait(void)
{

	if (q_use_sx)
		cv_wait(&q_cv, &q_sx);
	else
		cv_wait(&q_cv, &q_mtx);
}

static void
consumer(void *arg)
{

	for (;;) {
		q_lock();
		while (q_items == 0 && q_taken < NITEMS)
			q_wait();
		if (q_taken == NITEMS) {
			q_unlock();
			break;
		}
		q_items--;
		q_taken++;
		q_sum += q_taken;
		if (q_taken == NITEMS)
			cv_broadcast(&q_cv);
		q_unlock();
	}
	thread_done();
}

static void
producer(void *arg)
{
	int i;

	for (i = 0; i < NITEMS; i++) {
		q_lock();
		q_items++;
		cv_signal(&q_cv);
		q_unlock();
		if ((i & 63) == 0)
			kern_yield(PRI_USER);
	}
	thread_done();
}

static void
both(void *arg)
{

	if ((intptr_t)arg == 0)
		producer(arg);
	else
		consumer(arg);
}

static void
check_cv(void)
{
	sbintime_t t0, t;
	int error, use_sx;

	mtx_init(&q_mtx, "queue", NULL, MTX_DEF);
	sx_init(&q_sx, "queue sx");
	cv_init(&q_cv, "queue");
	for (use_sx = 0; use_sx < 2; use_sx++) {
		q_use_sx = use_sx;
		q_items = q_taken = q_sum = 0;
		run_threads(both, 3, use_sx ? "cvsx" : "cvmtx");
		CHECK(q_taken == NITEMS && q_sum == NITEMS * (NITEMS + 1) / 2,
		    "cv (%s): %d items taken, sum %d", use_sx ? "sx" : "mtx",
		    q_taken, q_sum);
	}

	/* A wait with a time limit and no signal. */
	mtx_lock(&q_mtx);
	t0 = sbinuptime();
	error = cv_timedwait(&q_cv, &q_mtx, hz / 10);
	t = sbinuptime() - t0;
	mtx_unlock(&q_mtx);
	CHECK(error == EWOULDBLOCK, "cv_timedwait gives %d", error);
	CHECK(t >= SBT_1MS * 90, "cv_timedwait returns after %d ms",
	    (int)(t / SBT_1MS));
}

/* wakeup_one(9) wakes up one thread of the channel. */
static int chan, woken;

static void
sleeper(void *arg)
{

	mtx_lock(&q_mtx);
	if (msleep(&chan, &q_mtx, 0, "chan", 30 * hz) == 0)
		woken++;
	mtx_unlock(&q_mtx);
	thread_done();
}

static void
wake_all_later(void *arg)
{
	int n;

	/* Wait until the three sleepers sleep. */
	pause("sleepers", hz / 5);
	wakeup_one(&chan);
	for (n = 0; n < 100 && woken == 0; n++)
		pause("woken", 1);
	pause("more", hz / 5);
	mtx_lock(&q_mtx);
	CHECK(woken == 1, "wakeup_one woke up %d threads", woken);
	mtx_unlock(&q_mtx);
	wakeup(&chan);
	thread_done();
}

static void
wake_one_thread(void *arg)
{

	if ((intptr_t)arg == 3)
		wake_all_later(arg);
	else
		sleeper(arg);
}

static void
check_wakeup_one(void)
{

	woken = 0;
	run_threads(wake_one_thread, 4, "wake");
	CHECK(woken == 3, "%d of 3 sleepers woke up", woken);
}

/* The sleep queues as LinuxKPI uses them. */
static struct thread *sq_td;
static int sq_error;

static void
sq_sleeper(void *arg)
{

	sleepq_lock(&sq_td);
	sq_td = curthread;
	sleepq_add(&sq_td, NULL, "sq", SLEEPQ_SLEEP, 0);
	sleepq_set_timeout(&sq_td, 10 * hz);
	sq_error = sleepq_timedwait(&sq_td, 0);
	thread_done();
}

static void
check_sleepq(void)
{
	int error;

	/* No signal: the time limit ends the wait. */
	sleepq_lock(&sq_error);
	sleepq_add(&sq_error, NULL, "sqt", SLEEPQ_SLEEP, 0);
	sleepq_set_timeout(&sq_error, hz / 20);
	error = sleepq_timedwait(&sq_error, 0);
	CHECK(error == EWOULDBLOCK, "sleepq_timedwait gives %d", error);

	/* A signal from another thread ends the wait. */
	sq_td = NULL;
	sq_error = -1;
	done = 0;
	error = kthread_add(sq_sleeper, NULL, NULL, NULL, 0, 0, "sq");
	CHECK(error == 0, "kthread_add gives %d", error);
	for (;;) {
		sleepq_lock(&sq_td);
		if (sq_td != NULL && TD_ON_SLEEPQ(sq_td))
			break;
		sleepq_release(&sq_td);
		pause("sqwait", 1);
	}
	sleepq_signal(&sq_td, SLEEPQ_SLEEP, 0, 0);
	sleepq_release(&sq_td);
	mtx_lock(&done_mtx);
	while (done < 1)
		if (msleep(&done, &done_mtx, 0, "done", 30 * hz) != 0)
			break;
	mtx_unlock(&done_mtx);
	CHECK(sq_error == 0, "the signalled sleepq_timedwait gives %d",
	    sq_error);
}

/* The owner of a mutex destroys it. */
static void
check_mtx_destroy_owned(void)
{
	struct mtx m, s;
	int crit;

	mtx_init(&m, "owned", NULL, MTX_DEF);
	mtx_lock(&m);
	mtx_destroy(&m);
	CHECK(m.mtx_lock == MTX_DESTROYED, "mtx_destroy of a held mutex: "
	    "lock word %#lx", (u_long)m.mtx_lock);

	crit = curthread->td_critnest;
	mtx_init(&s, "owned spin", NULL, MTX_SPIN);
	mtx_lock_spin(&s);
	mtx_destroy(&s);
	CHECK(curthread->td_critnest == crit, "mtx_destroy of a held spin "
	    "mutex: critical section depth %d, not %d",
	    curthread->td_critnest, crit);
}

/* No thread has the state TDS_RUNNING, also before its first sleep. */
static int new_state;

static void
state_thread(void *arg __unused)
{

	new_state = TD_GET_STATE(curthread);
	thread_done();
}

static void
check_thread_state(void)
{

	new_state = -1;
	run_threads(state_thread, 1, "state");
	CHECK(new_state != -1 && new_state != TDS_RUNNING,
	    "a new thread has the state %d", new_state);
}

int main(void);

int
main(void)
{

	fbsdkpi_init();
	mtx_init(&done_mtx, "done", NULL, MTX_DEF);

	check_thread_state();
	check_mtx_recurse();
	check_mtx_destroy_owned();
	check_sx();
	check_rw();
	check_cv();
	check_wakeup_one();
	check_sleepq();

	printf("%s: %d failures\n", failures ? "FAIL" : "ok", failures);
	return (failures != 0);
}
