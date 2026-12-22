/* The threads of VM and the VM lock. See docs/vm-threads.md.
 *
 * With the boot option vm_threads=N, VM starts N threads. They are a receive
 * pool (POOLRECV, docs/service-threads.md): the kernel gives a page fault or a
 * request to the thread on the CPU of the process. The first thread of VM, the
 * leader, receives too; only the leader gets the notifications. Without the
 * option, VM has one thread, and RS can do a live update of VM.
 *
 * A thread holds the VM lock while it handles a message, and releases it before
 * it receives. The lock is a ticket lock: the threads get it in the order in
 * which they ask for it. A thread that waits for a long time parks.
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
static volatile unsigned lock_serving = 1;	/* the ticket with the lock */

/*===========================================================================*
 *				vm_lock					     *
 *===========================================================================*/
void vm_lock(void)
{
	unsigned ticket = __sync_fetch_and_add(&lock_next, 1);
	struct lock_slot *ls;
	int i, r;

	for (i = 0; i < LOCK_SPINS && lock_serving != ticket; i++)
		__asm__ __volatile__("pause");
	if (lock_serving != ticket) {
		/* vm_unlock() changes lock_serving and then reads the slot.
		 * This thread writes the slot and then reads lock_serving:
		 * one of the two sees the change of the other.
		 */
		ls = &lock_slots[ticket % LOCK_SLOTS];
		ls->ls_thread = vm_self();
		__sync_synchronize();
		ls->ls_ticket = ticket;
		__sync_synchronize();
		while (lock_serving != ticket) {
			r = _ipc_park(NONE, NULL);
			if (r != OK && r != EALREADY && r != EINTR)
				panic("VM: park failed: %d", r);
		}
	}
	__sync_synchronize();
}

/*===========================================================================*
 *				vm_unlock				     *
 *===========================================================================*/
void vm_unlock(void)
{
/* Give the lock to the thread with the next ticket. An unpark can come to a
 * thread that does not park: a wait for the lock tests lock_serving again, and
 * a receive that it ends starts again.
 */
	unsigned next = lock_serving + 1;
	struct lock_slot *ls = &lock_slots[next % LOCK_SLOTS];

	__sync_synchronize();
	lock_serving = next;
	__sync_synchronize();
	if (ls->ls_ticket == next)
		(void) _ipc_unpark(ls->ls_thread->vt_lid, NULL);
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
	    _minix_ipcvecs.pool_receive == NULL)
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
void vm_threads_init(void) { }
void vm_threads_start(void) { }
void vm_thread_made(endpoint_t ep) { panic("VM: thread %d", ep); }

#endif /* !__x86_64__ */
