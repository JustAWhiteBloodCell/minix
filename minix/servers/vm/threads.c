/* The threads of VM and the VM lock. See docs/vm-threads.md.
 *
 * With the boot option vm_threads=N, VM starts N threads. They are a receive
 * pool (POOLRECV, docs/service-threads.md): the kernel gives a page fault or a
 * request to the thread on the CPU of the process. The first thread of VM, the
 * leader, receives too; only the leader gets the notifications. Without the
 * option, VM has one thread, and RS accepts a live update of VM.
 *
 * A thread holds the VM lock while it handles a message, and releases it before
 * it receives. In exclusive mode the thread is alone. In shared mode other
 * threads in shared mode run too: pagefault_shared() uses it, with the lock of
 * the space of the process (vm_space_trylock()) and the spin locks of the pages
 * (alloc.c) and of the slabs (slaballoc.c). The VM lock is a ticket lock: the
 * threads get it in the order in which they ask for it. A thread that waits for
 * a long time parks.
 *
 * A thread of VM must not have a page fault, thus its stack and its state are
 * static memory.
 */

#define _SYSTEM 1

#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/config.h>
#include <minix/const.h>
#include <minix/ipc.h>
#include <minix/syslib.h>
#include <minix/sysutil.h>
#include <minix/type.h>

#include <assert.h>
#include <string.h>

#include "glo.h"
#include "proto.h"
#include "util.h"
#include "vm.h"
#include "vmthread.h"

struct vm_thread vm_thread_main = {
	.vt_lid = VM_PROC_NR, .vt_fault_end = NONE
};
int vm_nthreads;			/* threads of the pool that VM made */

#if defined(__x86_64__)

/* The rounds that a thread waits for the VM lock on its CPU before it parks.
 * A park and an unpark cost more.
 */
#define LOCK_SPINS	2000

/* The slots of the threads that wait for the lock: more than the threads. */
#define LOCK_SLOTS	(2 * VM_THREADS_MAX)

struct vm_thread vm_thread_pool[VM_THREADS_MAX];
char vm_stacks[VM_THREADS_MAX][VM_STACKSIZE] __aligned(16);

static long threads_wanted;		/* the boot option vm_threads */

static struct lock_slot {
	volatile unsigned ls_ticket;	/* the ticket of the thread */
	struct vm_thread *volatile ls_thread;	/* the thread that parks */
} lock_slots[LOCK_SLOTS];
static volatile unsigned lock_next = 1;		/* the next ticket */
/* The ticket that can enter in shared mode, and in exclusive mode. A thread in
 * shared mode lets the next ticket enter in shared mode at once, and in
 * exclusive mode when it leaves.
 */
static volatile unsigned lock_shared = 1;
static volatile unsigned lock_excl = 1;

/*===========================================================================*
 *				lock_wait				     *
 *===========================================================================*/
static unsigned lock_wait(volatile unsigned *serving)
{
/* Take a ticket and wait until '*serving' has it. Return the ticket. */
	unsigned ticket = __sync_fetch_and_add(&lock_next, 1);
	struct lock_slot *ls;
	int i, r;

	for (i = 0; i < LOCK_SPINS && *serving != ticket; i++)
		VM_CPU_RELAX();
	if (*serving != ticket) {
		/* The thread that lets the ticket enter changes '*serving' and
		 * then reads the slot. This thread writes the slot and then
		 * reads '*serving': one of the two sees the change of the
		 * other.
		 */
		ls = &lock_slots[ticket % LOCK_SLOTS];
		ls->ls_thread = vm_self();
		__sync_synchronize();
		ls->ls_ticket = ticket;
		__sync_synchronize();
		while (*serving != ticket) {
			r = _ipc_park(NONE, NULL);
			if (r != OK && r != EALREADY && r != EINTR)
				panic("VM: park failed: %d", r);
		}
	}
	__sync_synchronize();
	return ticket;
}

/*===========================================================================*
 *				lock_wake				     *
 *===========================================================================*/
static void lock_wake(unsigned ticket)
{
/* Wake the thread with this ticket if it parks. It tests the lock again, thus an
 * unpark for the other mode has no effect. An unpark can also come to a thread
 * that does not park: a receive that it ends starts again.
 */
	struct lock_slot *ls = &lock_slots[ticket % LOCK_SLOTS];

	__sync_synchronize();
	if (ls->ls_ticket == ticket)
		(void) _ipc_unpark(ls->ls_thread->vt_lid, NULL);
}

/*===========================================================================*
 *				vm_lock					     *
 *===========================================================================*/
void vm_lock(void)
{
	(void) lock_wait(&lock_excl);
	alloc_limbo_stamp();
	if (fdref_must_reap())
		fdref_reap();
}

/*===========================================================================*
 *				vm_unlock				     *
 *===========================================================================*/
void vm_unlock(void)
{
	unsigned next = lock_excl + 1, excl;

	__sync_synchronize();
	lock_shared = next;
	/* The next thread can enter and leave in shared mode before this
	 * addition, and then it adds 1 too.
	 */
	excl = __sync_add_and_fetch(&lock_excl, 1);
	lock_wake(next);
	if (excl != next)
		lock_wake(excl);
}

/*===========================================================================*
 *				vm_lock_shared				     *
 *===========================================================================*/
void vm_lock_shared(void)
{
	unsigned ticket = lock_wait(&lock_shared);

	vm_self()->vt_shared = TRUE;
	lock_shared = ticket + 1;
	lock_wake(ticket + 1);
}

/*===========================================================================*
 *				vm_unlock_shared			     *
 *===========================================================================*/
void vm_unlock_shared(void)
{
	vm_self()->vt_shared = FALSE;
	lock_wake(__sync_add_and_fetch(&lock_excl, 1));
}

/*===========================================================================*
 *				vm_space_trylock			     *
 *===========================================================================*/
int vm_space_trylock(struct vmproc *vmp)
{
/* Lock the regions and the page table of a space, in shared mode. Return FALSE
 * if a different thread keeps the lock for a long time: the caller then handles
 * its request in exclusive mode, which waits without a spin.
 */
	int i;

	for (i = 0; i < LOCK_SPINS; i++) {
		if (!vmp->vm_busy &&
		    !__sync_lock_test_and_set(&vmp->vm_busy, 1))
			return TRUE;
		VM_CPU_RELAX();
	}
	return FALSE;
}

/*===========================================================================*
 *				vm_space_unlock				     *
 *===========================================================================*/
void vm_space_unlock(struct vmproc *vmp)
{
	__sync_lock_release(&vmp->vm_busy);
}

/*===========================================================================*
 *				thread_make				     *
 *===========================================================================*/
static void thread_make(void);

static void thread_entry(void)
{
/* The first function of a new thread. It lets VM make the next one. */
	vm_lock();
	thread_make();
	vm_loop();
	panic("VM: a thread stopped");
}

static void thread_make(void)
{
/* Ask PM for the next thread. VM cannot wait for the reply, because PM calls
 * VM_THREAD to make the thread; PM sends no reply. VM makes one thread at a
 * time: thus vm_thread_made() knows which thread PM makes.
 */
	message m;
	uintptr_t sp;

	if (vm_nthreads >= threads_wanted)
		return;

	/* The stack starts with a return address of 0. */
	sp = (uintptr_t) &vm_stacks[vm_nthreads + 1] - 16;
	sp -= sizeof(uintptr_t);
	*(uintptr_t *) sp = 0;

	memset(&m, 0, sizeof(m));
	m.m_type = PM_THREAD_CREATE;
	m.m_lc_pm_thread.entry = (vir_bytes) thread_entry;
	m.m_lc_pm_thread.stack = (vir_bytes) sp;
	/* PM calls VM while it handles this message: AMF_NOREPLY tells that
	 * the message is not the reply to a call of PM.
	 */
	if (asynsend3(PM_PROC_NR, &m, AMF_NOREPLY) != OK)
		panic("VM: cannot ask PM for a thread");
}

/*===========================================================================*
 *				vm_thread_made				     *
 *===========================================================================*/
void vm_thread_made(endpoint_t ep)
{
/* The kernel has made thread 'ep' of VM (do_thread()). It does not run yet. */
	struct vm_thread *vt;

	assert(vm_nthreads < threads_wanted);
	vt = &vm_thread_pool[vm_nthreads];
	vt->vt_lid = ep;
	vt->vt_fault_end = NONE;
	vm_nthreads++;
}

/*===========================================================================*
 *				vm_threads_init				     *
 *===========================================================================*/
void vm_threads_init(void)
{
	env_parse("vm_threads", "d", 0, &threads_wanted, 0, VM_THREADS_MAX);
	if (_minix_ipcvecs.park == NULL || _minix_ipcvecs.unpark == NULL ||
	    _minix_ipcvecs.pool_receive == NULL ||
	    _minix_ipcvecs.faultrec == NULL)
		threads_wanted = 0;
}

/*===========================================================================*
 *				vm_threads_start			     *
 *===========================================================================*/
void vm_threads_start(void)
{
/* A process of a user forks: PM and SCHED handle requests, thus VM can start
 * its threads.
 */
	static int started;

	if (started)
		return;
	started = TRUE;
	thread_make();
}

#else /* !__x86_64__ */

/* The kernel has no park and pool calls for these architectures. */
void vm_lock(void) { }
void vm_unlock(void) { }
void vm_lock_shared(void) { panic("VM: no shared mode"); }
void vm_unlock_shared(void) { }
int vm_space_trylock(struct vmproc *vmp) { return FALSE; }
void vm_space_unlock(struct vmproc *vmp) { }
void vm_threads_init(void) { }
void vm_threads_start(void) { }
void vm_thread_made(endpoint_t ep) { panic("VM: thread %d", ep); }

#endif /* !__x86_64__ */
