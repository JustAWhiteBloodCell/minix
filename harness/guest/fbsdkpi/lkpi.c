/*
 * Check the Linux kernel interfaces of LinuxKPI (liblinuxkpi) on the
 * FreeBSD driver shim (libfbsdkpi): kmalloc, the Linux task of a thread
 * (current), kthreads, mutexes and spin locks, jiffies, completions, work
 * queues and delayed work, RCU, tasklets, hrtimers, IDR and xarray.
 *
 * jiffies: Linux code waits with jiffies (time_after(), the time limit of
 * wait_for_completion_timeout() and of delayed work). The shim had no tick
 * counter. The check sleeps for a time and compares the change of jiffies
 * with the time.
 *
 * current: LinuxKPI finds the task of a thread ID with tdfind(9) and the
 * process with pfind(9) (pid_task(), get_pid_task()). The shim had no list
 * of the threads of its process. The check finds the task of each kthread
 * with its thread ID.
 *
 * Fences: smp_mb() is the FreeBSD atomic_thread_fence_seq_cst(), whose
 * kernel form writes the per-CPU data at %gs:0x100. A process has no
 * per-CPU data at %gs: the first smp_mb() (in the start of LinuxKPI)
 * stopped the program with SIGSEGV (see also kserv.c).
 *
 * The program is Linux kernel code. Compile it with the flags of LinuxKPI
 * (LINUXKPI_CC in harness/mxh/suites.py) and link it statically with
 * -llinuxkpi -lfbsdkpi -lsys -lpthread.
 */
#include <linux/atomic.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/hrtimer.h>
#include <linux/idr.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/kthread.h>
#include <linux/mutex.h>
#include <linux/pid.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>
#include <linux/xarray.h>

#include <fbsdkpi.h>

static int failures;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf("\n");						\
		failures++;						\
	}								\
} while (0)

/* The time since an earlier time, in milliseconds. */
static long
ms_since(ktime_t t0)
{

	return ((long)ktime_ms_delta(ktime_get(), t0));
}

static void
check_kmalloc(void)
{
	char *p, *q;
	int i;

	p = kzalloc(100, GFP_KERNEL);
	CHECK(p != NULL, "kzalloc: NULL");
	if (p == NULL)
		return;
	for (i = 0; i < 100; i++)
		if (p[i] != 0)
			break;
	CHECK(i == 100, "kzalloc: byte %d is not 0", i);
	memset(p, 0xa5, 100);
	q = krealloc(p, 5000, GFP_KERNEL);
	CHECK(q != NULL && (u_char)q[99] == 0xa5, "krealloc: data lost");
	kfree(q);
	p = kvmalloc(1 << 20, GFP_KERNEL);
	CHECK(p != NULL, "kvmalloc 1 MB: NULL");
	if (p != NULL)
		p[(1 << 20) - 1] = 1;
	kvfree(p);
}

static void
check_jiffies(void)
{
	unsigned long j0, dj;
	ktime_t t0;
	long ms;

	CHECK(HZ > 0, "HZ is %d", HZ);
	j0 = jiffies;
	t0 = ktime_get();
	msleep(200);
	dj = jiffies - j0;
	ms = ms_since(t0);
	/* The counter can be late by one tick of the system clock. */
	CHECK(jiffies_to_msecs(dj) + 50 >= (unsigned long)ms &&
	    jiffies_to_msecs(dj) <= (unsigned long)ms + 50,
	    "jiffies: %lu ms in %ld ms", (u_long)jiffies_to_msecs(dj), ms);
	CHECK(time_after(jiffies, j0), "time_after(jiffies, j0) is false");
}

/* kthreads: each increments a counter under a spin lock and a mutex, and
 * finds its own task with its thread ID. */
#define NTHREADS	4
#define NLOOPS		2000

static DEFINE_SPINLOCK(count_lock);
static DEFINE_MUTEX(count_mutex);
static int spin_count, mutex_count;
static atomic_t task_found, threads_done;

static int
counter_thread(void *arg __unused)
{
	struct task_struct *t;
	int i;

	for (i = 0; i < NLOOPS; i++) {
		spin_lock(&count_lock);
		spin_count++;
		spin_unlock(&count_lock);
		mutex_lock(&count_mutex);
		mutex_count++;
		if ((i & 63) == 0)
			cond_resched();
		mutex_unlock(&count_mutex);
	}
	t = get_pid_task(current->pid, PIDTYPE_PID);
	if (t == current)
		atomic_inc(&task_found);
	if (t != NULL)
		put_task_struct(t);
	atomic_inc(&threads_done);
	while (!kthread_should_stop())
		msleep(1);
	return (0);
}

static void
check_kthreads(void)
{
	struct task_struct *t[NTHREADS];
	int i;

	CHECK(current != NULL, "current is NULL");
	for (i = 0; i < NTHREADS; i++) {
		t[i] = kthread_run(counter_thread, NULL, "lkpi%d", i);
		CHECK(!IS_ERR(t[i]), "kthread_run %d failed", i);
	}
	/* A kthread that is stopped before it runs does not call its function. */
	for (i = 0; i < 10000 && atomic_read(&threads_done) < NTHREADS; i++)
		msleep(1);
	for (i = 0; i < NTHREADS; i++)
		if (!IS_ERR(t[i]))
			kthread_stop(t[i]);
	CHECK(spin_count == NTHREADS * NLOOPS, "spin lock: count %d, not %d",
	    spin_count, NTHREADS * NLOOPS);
	CHECK(mutex_count == NTHREADS * NLOOPS, "mutex: count %d, not %d",
	    mutex_count, NTHREADS * NLOOPS);
	CHECK(atomic_read(&task_found) == NTHREADS,
	    "get_pid_task: %d of %d kthreads found their task",
	    atomic_read(&task_found), NTHREADS);
}

/* Completions, work and delayed work. */
static struct completion work_done;
static ktime_t work_t0;
static long work_ms;

static void
work_fn(struct work_struct *w __unused)
{

	complete(&work_done);
}

static void
dwork_fn(struct work_struct *w __unused)
{

	work_ms = ms_since(work_t0);
	complete(&work_done);
}

static void
check_work(void)
{
	struct work_struct w;
	struct delayed_work dw;
	struct workqueue_struct *wq;
	unsigned long left;
	ktime_t t0;
	long ms;

	init_completion(&work_done);
	/* A time limit that passes. */
	t0 = ktime_get();
	left = wait_for_completion_timeout(&work_done,
	    msecs_to_jiffies(100));
	ms = ms_since(t0);
	CHECK(left == 0, "wait_for_completion_timeout: %lu left", left);
	CHECK(ms >= 90 && ms < 1000,
	    "wait_for_completion_timeout(100 ms) took %ld ms", ms);

	INIT_WORK(&w, work_fn);
	CHECK(queue_work(system_wq, &w), "queue_work: false");
	left = wait_for_completion_timeout(&work_done, msecs_to_jiffies(2000));
	CHECK(left != 0, "work did not run");
	flush_work(&w);

	wq = alloc_workqueue("lkpi", WQ_UNBOUND, 1);
	CHECK(wq != NULL, "alloc_workqueue: NULL");
	if (wq == NULL)
		return;
	INIT_DELAYED_WORK(&dw, dwork_fn);
	work_t0 = ktime_get();
	queue_delayed_work(wq, &dw, msecs_to_jiffies(100));
	left = wait_for_completion_timeout(&work_done, msecs_to_jiffies(2000));
	CHECK(left != 0, "delayed work did not run");
	CHECK(work_ms >= 90 && work_ms < 1000,
	    "delayed work (100 ms) ran after %ld ms", work_ms);
	flush_workqueue(wq);
	destroy_workqueue(wq);
}

/* RCU: synchronize_rcu() waits for the readers; call_rcu() runs later. */
struct rcu_obj {
	int		value;
	struct rcu_head	rcu;
};

static struct rcu_obj *rcu_ptr;
static atomic_t rcu_freed;

static void
rcu_free(struct rcu_head *h)
{

	kfree(container_of(h, struct rcu_obj, rcu));
	atomic_inc(&rcu_freed);
}

static void
check_rcu(void)
{
	struct rcu_obj *o, *n;
	int v;

	o = kzalloc(sizeof(*o), GFP_KERNEL);
	o->value = 1;
	rcu_assign_pointer(rcu_ptr, o);
	rcu_read_lock();
	v = rcu_dereference(rcu_ptr)->value;
	rcu_read_unlock();
	CHECK(v == 1, "rcu_dereference: %d", v);
	n = kzalloc(sizeof(*n), GFP_KERNEL);
	n->value = 2;
	rcu_assign_pointer(rcu_ptr, n);
	synchronize_rcu();
	kfree(o);
	call_rcu(&n->rcu, rcu_free);
	rcu_ptr = NULL;
	rcu_barrier();
	CHECK(atomic_read(&rcu_freed) == 1, "call_rcu: callback did not run");
}

/* Tasklets and hrtimers. */
static atomic_t tasklet_ran;

static void
tasklet_fn(unsigned long data)
{

	atomic_add((int)data, &tasklet_ran);
}

static atomic_t hrtimer_ran;
static ktime_t hrtimer_t0;
static long hrtimer_ms;

static enum hrtimer_restart
hrtimer_fn(struct hrtimer *h __unused)
{

	hrtimer_ms = ms_since(hrtimer_t0);
	atomic_inc(&hrtimer_ran);
	return (HRTIMER_NORESTART);
}

static void
check_tasklet_hrtimer(void)
{
	struct tasklet_struct tl;
	struct hrtimer ht;
	int i;

	/* tasklet_init() of LinuxKPI does not clear the state: it does an OR
	 * of 0 with atomic_set_int(). Linux drivers keep tasklets in memory
	 * that is set to zero, as here. */
	memset(&tl, 0, sizeof(tl));
	tasklet_init(&tl, tasklet_fn, 5);
	tasklet_schedule(&tl);
	for (i = 0; i < 200 && atomic_read(&tasklet_ran) == 0; i++)
		msleep(10);
	CHECK(atomic_read(&tasklet_ran) == 5, "tasklet: %d",
	    atomic_read(&tasklet_ran));
	tasklet_kill(&tl);

	hrtimer_init(&ht, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	ht.function = hrtimer_fn;
	hrtimer_t0 = ktime_get();
	hrtimer_start(&ht, ms_to_ktime(50), HRTIMER_MODE_REL);
	for (i = 0; i < 200 && atomic_read(&hrtimer_ran) == 0; i++)
		msleep(10);
	CHECK(atomic_read(&hrtimer_ran) == 1, "hrtimer did not run");
	CHECK(hrtimer_ms >= 45 && hrtimer_ms < 1000,
	    "hrtimer (50 ms) ran after %ld ms", hrtimer_ms);
	hrtimer_cancel(&ht);
}

static DEFINE_XARRAY_ALLOC(xa);

static void
check_idr_xarray(void)
{
	struct idr idr;
	int id[3], i;
	u32 xid;

	idr_init(&idr);
	for (i = 0; i < 3; i++) {
		id[i] = idr_alloc(&idr, &id[i], 1, 0, GFP_KERNEL);
		CHECK(id[i] >= 1, "idr_alloc: %d", id[i]);
	}
	CHECK(id[0] != id[1] && id[1] != id[2], "idr_alloc: same IDs");
	CHECK(idr_find(&idr, id[1]) == &id[1], "idr_find: wrong pointer");
	idr_remove(&idr, id[1]);
	CHECK(idr_find(&idr, id[1]) == NULL, "idr_remove: still there");
	idr_destroy(&idr);

	CHECK(xa_alloc(&xa, &xid, &xid, xa_limit_32b, GFP_KERNEL) == 0,
	    "xa_alloc failed");
	CHECK(xa_load(&xa, xid) == &xid, "xa_load: wrong pointer");
	xa_store(&xa, 1000, &i, GFP_KERNEL);
	CHECK(xa_load(&xa, 1000) == &i, "xa_store/xa_load at 1000");
	xa_erase(&xa, 1000);
	CHECK(xa_load(&xa, 1000) == NULL, "xa_erase: still there");
	xa_destroy(&xa);
}

/* The time limit of the program (libc: the program is kernel code). */
unsigned int alarm(unsigned int);

#define RUN(f) do {							\
	printf("%s\n", #f);						\
	f();								\
} while (0)

int main(void);

int
main(void)
{

	alarm(120);
	fbsdkpi_init();
	RUN(check_kmalloc);
	RUN(check_jiffies);
	RUN(check_kthreads);
	RUN(check_work);
	RUN(check_rcu);
	RUN(check_tasklet_hrtimer);
	RUN(check_idr_xarray);
	printf("%s: %d failures\n", failures ? "FAIL" : "ok", failures);
	return (failures != 0);
}
