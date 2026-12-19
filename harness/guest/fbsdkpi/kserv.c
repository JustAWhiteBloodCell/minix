/*
 * Check the virtual CPU of the FreeBSD driver shim (libfbsdkpi) and the
 * FreeBSD services that the RCU, the work queues and the DMA code of
 * LinuxKPI use: critical sections, the per-CPU data (PCPU, DPCPU),
 * mi_switch(), epochs (ck_epoch), pctrie and group taskqueues.
 *
 * Critical sections: the RCU of LinuxKPI changes the epoch record of a
 * CPU in a critical section and expects that no other thread changes it
 * at the same time. critical_enter() of the shim only counted its depth,
 * thus two threads changed the record together. The check increments a
 * counter in critical sections from many threads, with a yield between
 * the read and the write: a lost increment shows that critical sections
 * do not exclude each other.
 *
 * Fences: the store-load barrier of atomic_thread_fence_seq_cst() (the
 * LinuxKPI smp_mb()) of the FreeBSD kernel writes a word of the per-CPU
 * data at %gs:0x100. A process has no per-CPU data at %gs, thus the
 * barrier stopped the process with SIGSEGV. The check runs the fences
 * and a Dekker handshake of two threads that needs them.
 *
 * The program is FreeBSD kernel code. Compile it with the flags of FreeBSD
 * code (FBSDKPI_CC in harness/mxh/suites.py) and link it with -lfbsdkpi
 * -lpthread.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/gtaskqueue.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/pcpu.h>
#include <sys/pctrie.h>
#include <sys/proc.h>
#include <sys/sched.h>
#include <sys/smp.h>

#include <vm/uma.h>

#include <ck_epoch.h>

#include <fbsdkpi.h>

static MALLOC_DEFINE(M_KSERV, "kserv", "kserv test");

static int failures;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf("\n");						\
		failures++;						\
	}								\
} while (0)

#define NTHREADS	4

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

static void
run_threads(void (*func)(void *), int n, const char *name)
{
	int i;

	done = 0;
	for (i = 0; i < n; i++)
		kthread_add(func, (void *)(intptr_t)i, NULL, NULL, 0, 0,
		    "%s%d", name, i);
	mtx_lock(&done_mtx);
	while (done < n)
		if (msleep(&done, &done_mtx, 0, "done", 30 * hz) != 0)
			break;
	CHECK(done == n, "%s: %d of %d threads ended", name, done, n);
	mtx_unlock(&done_mtx);
}

/* Critical sections exclude each other. */
#define NLOOPS		2000

static volatile int counter;

static void
crit_thread(void *arg)
{
	int i, v;

	for (i = 0; i < NLOOPS; i++) {
		critical_enter();
		v = counter;
		if ((i & 7) == 0)
			kern_yield(PRI_USER);
		counter = v + 1;
		critical_exit();
	}
	thread_done();
}

static void
check_critical(void)
{

	counter = 0;
	run_threads(crit_thread, NTHREADS, "crit");
	CHECK(counter == NTHREADS * NLOOPS,
	    "critical sections: the counter is %d, not %d", counter,
	    NTHREADS * NLOOPS);
}

/* One virtual CPU with per-CPU data. */
DPCPU_DEFINE_STATIC(int, test_dpcpu);

/* Dekker: each thread sets its flag, makes a full fence and reads the flag
 * of the other thread. Without the store-load barrier, both threads can
 * read 0. */
#define DEKKER_LOOPS	2000

static volatile int dekker_flag[2], dekker_seen[2];
static volatile int dekker_round, dekker_ready[2];
static int dekker_both_zero;

static void
dekker_thread(void *arg)
{
	int me = (int)(intptr_t)arg, r;

	for (r = 1; r <= DEKKER_LOOPS; r++) {
		while (dekker_round < r)
			kern_yield(PRI_USER);
		dekker_flag[me] = r;
		atomic_thread_fence_seq_cst();
		dekker_seen[me] = dekker_flag[1 - me];
		atomic_store_rel_int((volatile u_int *)&dekker_ready[me], r);
	}
	thread_done();
}

static void
check_fence(void)
{
	int r;

	atomic_thread_fence_seq_cst();
	atomic_thread_fence_acq_rel();
	done = 0;
	kthread_add(dekker_thread, (void *)0, NULL, NULL, 0, 0, "dekker0");
	kthread_add(dekker_thread, (void *)1, NULL, NULL, 0, 0, "dekker1");
	for (r = 1; r <= DEKKER_LOOPS; r++) {
		atomic_store_rel_int((volatile u_int *)&dekker_round, r);
		while (atomic_load_acq_int((volatile u_int *)&dekker_ready[0]) <
		    (u_int)r ||
		    atomic_load_acq_int((volatile u_int *)&dekker_ready[1]) <
		    (u_int)r)
			kern_yield(PRI_USER);
		if (dekker_seen[0] < r && dekker_seen[1] < r)
			dekker_both_zero++;
	}
	mtx_lock(&done_mtx);
	while (done < 2)
		if (msleep(&done, &done_mtx, 0, "done", 30 * hz) != 0)
			break;
	mtx_unlock(&done_mtx);
	CHECK(done == 2, "fence: %d of 2 threads ended", done);
	CHECK(dekker_both_zero == 0,
	    "fence: both threads missed the flag of the other in %d of %d "
	    "rounds", dekker_both_zero, DEKKER_LOOPS);
}

static void
check_pcpu(void)
{
	struct thread *td = curthread;
	int cpu, n = 0;

	CHECK(mp_ncpus == 1 && mp_maxid == 0 && curcpu == 0,
	    "pcpu: mp_ncpus %d, mp_maxid %u, curcpu %d", mp_ncpus, mp_maxid,
	    curcpu);
	CPU_FOREACH(cpu)
		n++;
	CHECK(n == 1, "pcpu: CPU_FOREACH gives %d CPUs", n);
	DPCPU_SET(test_dpcpu, 42);
	CHECK(DPCPU_ID_GET(0, test_dpcpu) == 42 && DPCPU_GET(test_dpcpu) == 42,
	    "pcpu: DPCPU of CPU 0 is not the current DPCPU");
	CHECK(pcpu_find(0) == get_pcpu(), "pcpu: pcpu_find(0)");

	/* mi_switch() releases the thread lock, as in FreeBSD. */
	thread_lock(td);
	mi_switch(SW_VOL);
	CHECK(!mtx_owned(td->td_lock) && td->td_critnest == 0,
	    "mi_switch: the thread lock is owned (critnest %d)",
	    td->td_critnest);
	if (mtx_owned(td->td_lock))
		thread_unlock(td);

	sched_bind(td, 0);
	CHECK(sched_is_bound(td), "sched_bind: the thread is not bound");
	sched_unbind(td);
	CHECK(!sched_is_bound(td), "sched_unbind: the thread is bound");
}

/* ck_epoch: ck_epoch_synchronize() waits for a reader in a section. */
static ck_epoch_t test_epoch;
static ck_epoch_record_t reader_rec, writer_rec;
static volatile int reader_in, reader_left;

static void
reader_thread(void *arg)
{
	ck_epoch_section_t section;

	ck_epoch_begin(&reader_rec, &section);
	reader_in = 1;
	pause("reader", hz / 5);
	reader_left = 1;
	ck_epoch_end(&reader_rec, &section);
	thread_done();
}

static void
check_epoch(void)
{
	int n;

	ck_epoch_init(&test_epoch);
	ck_epoch_register(&test_epoch, &reader_rec, NULL);
	ck_epoch_register(&test_epoch, &writer_rec, NULL);
	done = 0;
	kthread_add(reader_thread, NULL, NULL, NULL, 0, 0, "reader");
	for (n = 0; n < 1000 && !reader_in; n++)
		pause("rdwait", 1);
	CHECK(reader_in, "epoch: the reader did not start");
	ck_epoch_synchronize(&writer_rec);
	CHECK(reader_left, "epoch: ck_epoch_synchronize returned while a "
	    "reader was in a section");
	mtx_lock(&done_mtx);
	while (done < 1)
		if (msleep(&done, &done_mtx, 0, "done", 30 * hz) != 0)
			break;
	mtx_unlock(&done_mtx);
}

/* pctrie: insert, lookup and remove with nodes from a UMA zone. */
struct entry {
	uint64_t	key;
	int		value;
};

static uma_zone_t node_zone;

static void *
node_alloc(struct pctrie *ptree)
{

	return (uma_zalloc(node_zone, M_NOWAIT));
}

static void
node_free(struct pctrie *ptree, void *node)
{

	uma_zfree(node_zone, node);
}

PCTRIE_DEFINE(TEST, entry, key, node_alloc, node_free);

#define NENTRIES	500

static void
check_pctrie(void)
{
	static struct entry e[NENTRIES];
	struct pctrie tree;
	struct entry *p;
	int i, bad = 0;

	node_zone = uma_zcreate("test pctrie", pctrie_node_size(), NULL, NULL,
	    pctrie_zone_init, NULL, UMA_ALIGN_PTR, 0);
	pctrie_init(&tree);
	for (i = 0; i < NENTRIES; i++) {
		e[i].key = (uint64_t)i * 7919 + ((uint64_t)i << 40);
		e[i].value = i;
		if (TEST_PCTRIE_INSERT(&tree, &e[i]) != 0)
			bad++;
	}
	CHECK(bad == 0, "pctrie: %d inserts failed", bad);
	for (i = 0; i < NENTRIES; i++) {
		p = TEST_PCTRIE_LOOKUP(&tree, e[i].key);
		if (p != &e[i])
			bad++;
	}
	CHECK(bad == 0, "pctrie: %d lookups failed", bad);
	CHECK(TEST_PCTRIE_LOOKUP(&tree, 1) == NULL,
	    "pctrie: a lookup of a key that is not there");
	for (i = 0; i < NENTRIES; i++)
		TEST_PCTRIE_REMOVE(&tree, e[i].key);
	CHECK(pctrie_is_empty(&tree), "pctrie: not empty after the removes");
	uma_zdestroy(node_zone);
}

/* Group taskqueues: a task of the softirq group runs in its thread. */
static struct grouptask gtask;
static struct thread *gtask_td;
static int gtask_runs;

static void
gtask_func(void *ctx)
{

	mtx_lock(&done_mtx);
	gtask_runs++;
	gtask_td = curthread;
	wakeup(&gtask_runs);
	mtx_unlock(&done_mtx);
}

static void
check_gtaskqueue(void)
{
	int error;

	GROUPTASK_INIT(&gtask, 0, gtask_func, &gtask);
	error = taskqgroup_attach_cpu(qgroup_softirq, &gtask, &gtask, 0, NULL,
	    NULL, "test");
	CHECK(error == 0, "taskqgroup_attach_cpu gives %d", error);
	if (error != 0)
		return;
	GROUPTASK_ENQUEUE(&gtask);
	mtx_lock(&done_mtx);
	while (gtask_runs == 0)
		if (msleep(&gtask_runs, &done_mtx, 0, "gtask", 10 * hz) != 0)
			break;
	mtx_unlock(&done_mtx);
	CHECK(gtask_runs == 1, "gtaskqueue: the task ran %d times",
	    gtask_runs);
	CHECK(gtask_td != NULL && gtask_td != curthread,
	    "gtaskqueue: the task did not run in the thread of the group");
	taskqgroup_detach(qgroup_softirq, &gtask);
}

int main(void);

int
main(void)
{

	fbsdkpi_init();
	mtx_init(&done_mtx, "done", NULL, MTX_DEF);
	check_critical();
	check_fence();
	check_pcpu();
	check_epoch();
	check_pctrie();
	check_gtaskqueue();
	printf("%s: %d failures\n", failures ? "FAIL" : "ok", failures);
	return (failures != 0);
}
