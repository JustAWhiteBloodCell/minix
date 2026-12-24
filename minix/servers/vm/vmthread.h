#ifndef VMTHREAD_H
#define VMTHREAD_H 1

#include <stdint.h>

#include "vm.h"

/* The most threads of the pool, and the size of the stack of each. */
#define VM_THREADS_MAX	16
#define VM_STACKSIZE	65536

/* The length of the text of a page fault (pf_errstr()). */
#define PF_ERRSTR_LEN	100

/* The free slab objects that a thread keeps for itself, for some sizes
 * (slaballoc.c). Threads in shared mode then take the slab lock once for a
 * batch of objects, not for each object. A fork allocates an object for each
 * page of the parent, and an exit frees them, often in a different thread.
 */
#define VM_SLAB_SIZES	8	/* sizes in the cache of a thread */
#define VM_SLAB_OBJS	64	/* objects of one size, at most */
#define VM_SLAB_BATCH	32	/* objects that one take of the lock moves */

struct vm_slab_cache {
	int		sc_bytes;	/* the size of the objects */
	int		sc_n;		/* the number of objects */
	void		*sc_obj[VM_SLAB_OBJS];
};

/* The state of the request that a thread of VM handles, and of the end of its
 * last request. Each thread has one (docs/vm-threads.md).
 */
struct vm_thread {
	endpoint_t	vt_lid;		/* the endpoint of the thread */
	int		vt_shared;	/* it has the VM lock in shared mode */

	/* The process whose page fault the thread handled, or NONE. VM
	 * lets it run again in the trap of its next receive (FAULTREC,
	 * see main.c): this saves the kernel call VMCTL_CLEAR_PAGEFAULT.
	 * The thread has no lock at that time. Thus a different thread that
	 * changes the page table of the process looks at this field
	 * (vm_fault_ends()): the process can run at any time.
	 */
	volatile endpoint_t vt_fault_end;

	/* The spaces that the thread stopped (pt_inhibit()). */
	struct vmproc	*vt_inhibited[NR_PROCS];
	int		vt_ninhibited;

	/* The allocations of the request are for a user process. */
	int		vt_alloc_user;

	struct vm_slab_cache vt_slab[VM_SLAB_SIZES];

	char		vt_errstr[PF_ERRSTR_LEN];
	struct vm_region_info vt_vri[MAX_VRI_COUNT];
};

extern struct vm_thread vm_thread_main;
extern struct vm_thread vm_thread_pool[VM_THREADS_MAX];
extern char vm_stacks[VM_THREADS_MAX][VM_STACKSIZE];
extern int vm_nthreads;

#if defined(__x86_64__)
/* The thread that calls, from its stack pointer. */
static inline struct vm_thread *vm_self(void)
{
	size_t off = (uintptr_t) __builtin_frame_address(0) -
	    (uintptr_t) vm_stacks;

	if (off < sizeof(vm_stacks))
		return &vm_thread_pool[off / VM_STACKSIZE];
	return &vm_thread_main;
}
#else
#define vm_self()	(&vm_thread_main)
#endif

/* Tell if VM has threads or starts them. */
static inline int vm_threaded(void)
{
	return vm_nthreads > 0;
}

#if defined(__x86_64__)
#define VM_CPU_RELAX()	__asm__ __volatile__("pause")
#else
#define VM_CPU_RELAX()	do { } while (0)
#endif

/* A spin lock that protects state of VM from the other threads in shared mode.
 * A thread in exclusive mode is alone and does not take it. A thread that has a
 * spin lock makes no kernel call and does not park.
 */
struct vm_spin {
	volatile int	sl_held;
};

static inline void vm_spin_lock(struct vm_spin *sl)
{
	if (!vm_self()->vt_shared)
		return;
	while (__sync_lock_test_and_set(&sl->sl_held, 1))
		while (sl->sl_held)
			VM_CPU_RELAX();
}

static inline void vm_spin_unlock(struct vm_spin *sl)
{
	if (vm_self()->vt_shared)
		__sync_lock_release(&sl->sl_held);
}

/* Change a counter that threads in shared mode change together, and return its
 * new value. A thread in exclusive mode is alone: it does not pay for an atomic
 * instruction, which fork(2) would do for each page.
 */
#define VM_COUNT_ADD(var, n)						\
	(vm_self()->vt_shared ? __sync_add_and_fetch(&(var), (n)) :	\
	    ((var) += (n)))

/* Tell if a thread lets process 'ep' run again after its page fault. */
static inline int vm_fault_ends(endpoint_t ep)
{
	int i;

	if (!vm_threaded())
		return FALSE;
	for (i = 0; i < vm_nthreads; i++)
		if (vm_thread_pool[i].vt_fault_end == ep)
			return TRUE;
	return vm_thread_main.vt_fault_end == ep;
}

void vm_threads_init(void);
void vm_threads_start(void);
void vm_thread_made(endpoint_t ep);
void vm_lock(void);
void vm_unlock(void);
void vm_lock_shared(void);
void vm_unlock_shared(void);
int vm_space_trylock(struct vmproc *vmp);
void vm_space_unlock(struct vmproc *vmp);

void vm_loop(void);

#endif /* VMTHREAD_H */
