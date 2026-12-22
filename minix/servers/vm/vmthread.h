#ifndef VMTHREAD_H
#define VMTHREAD_H 1

#include <stdint.h>

#include "vm.h"

/* The most threads of the pool, and the size of the stack of each. */
#define VM_THREADS_MAX	16
#define VM_STACKSIZE	65536

/* The length of the text of a page fault (pf_errstr()). */
#define PF_ERRSTR_LEN	100

/* The state of the request that a thread of VM handles, and of the end of its
 * last request. Each thread has one (docs/vm-threads.md).
 */
struct vm_thread {
	endpoint_t	vt_lid;		/* the endpoint of the thread */

	/* The process whose page fault the thread handled, or NONE. VM
	 * lets it run again in the trap of its next receive (FAULTREC,
	 * see main.c): this saves the kernel call VMCTL_CLEAR_PAGEFAULT.
	 * Only VM without a pool uses it.
	 */
	endpoint_t	vt_fault_end;

	/* The spaces that the thread stopped (pt_inhibit()). */
	struct vmproc	*vt_inhibited[NR_PROCS];
	int		vt_ninhibited;

	/* The allocations of the request are for a user process. */
	int		vt_alloc_user;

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

void vm_threads_init(void);
void vm_threads_start(void);
void vm_thread_made(endpoint_t ep);
void vm_lock(void);
void vm_unlock(void);

void vm_loop(void);

#endif /* VMTHREAD_H */
