#ifndef VMTHREAD_H
#define VMTHREAD_H 1

#include "vm.h"

/* The length of the text of a page fault (pf_errstr()). */
#define PF_ERRSTR_LEN	100

/* The state of the request that a thread of VM handles, and of the end of its
 * last request. Each thread has one (docs/vm-threads.md).
 */
struct vm_thread {
	/* The process whose page fault the thread handled, or NONE. The
	 * thread lets it run again in the trap of its next receive (FAULTREC,
	 * see main.c): this saves the kernel call VMCTL_CLEAR_PAGEFAULT.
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

/* The thread that calls. */
#define vm_self()	(&vm_thread_main)

#endif /* VMTHREAD_H */
