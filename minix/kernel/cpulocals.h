/* Implementation of CPU local variables generics */
#ifndef __CPULOCALS_H__
#define __CPULOCALS_H__

#ifndef __ASSEMBLY__

/*
 * The variables of each CPU start at a new pair of cache lines: the CPUs
 * change them at each kernel entry, and the hardware can load the two lines
 * of a pair together.
 */
#define CPULOCAL_ALIGN	128

#ifdef CONFIG_SMP

/* SMP */

#define CPULOCAL_ARRAY	[CONFIG_MAX_CPUS]

#define get_cpu_var(cpu, name)		__cpu_local_vars[cpu].name
#define get_cpu_var_ptr(cpu, name)	(&(get_cpu_var(cpu, name)))
#define get_cpulocal_var(name)		get_cpu_var(cpuid, name)
#define get_cpulocal_var_ptr(name)	get_cpu_var_ptr(cpuid, name)


#else

/* single CPU */

#define CPULOCAL_ARRAY

#define get_cpulocal_var(name)		__cpu_local_vars.name
#define get_cpulocal_var_ptr(name)	&(get_cpulocal_var(name))
#define get_cpu_var(cpu, name)		get_cpulocal_var(name)
#define get_cpu_var_ptr(cpu, name)	get_cpulocal_var_ptr(name)

#endif

/*
 * The global cpu local variables in use
 */
extern struct __cpu_local_vars {

/* Process scheduling information and the kernel reentry count. */
	struct proc *proc_ptr;/* pointer to currently running process */
	struct proc *bill_ptr;/* process to bill for clock ticks */
	struct proc idle_proc;/* stub for an idle process */

/* 
 * signal whether pagefault is already being handled to detect recursive
 * pagefaults
 */
	int pagefault_handled;

/*
 * which processpage tables are loaded right now. We need to know this because
 * some processes are loaded in each process pagetables and don't have their own
 * pagetables. Therefore we cannot use the proc_ptr pointer
 */
	struct proc * ptproc;

/*
 * SMP: VM has changed the page table that this CPU has loaded. The CPU
 * flushes its TLB before it returns to user mode.
 */
	int tlb_flush_pending;

/* The kernel copies memory of processes: a page fault of the copy ends it
 * with an error (PHYS_COPY_CATCH()).
 */
	int catch_pagefaults;

/* The user process that has this CPU in its lwpctl structure, or NULL. */
	struct proc * lwpctl_proc;

/* CPU private run queues */
	struct proc * run_q_head[NR_SCHED_QUEUES]; /* ptrs to ready list headers */
	struct proc * run_q_tail[NR_SCHED_QUEUES]; /* ptrs to ready list tails */
	struct proc * pool_waiting; /* threads in POOLRECV, in order */
	int cpu_is_idle; /* let the others know that you are idle */
	int idle_timer_set; /* idle() changed the timer before the halt */

/* SMP: the CPUs that get a schedule IPI when this CPU releases the BKL */
	unsigned ipi_pending;

	int idle_interrupted; /* to interrupt busy-idle
						     while profiling */

	u64_t tsc_ctr_switch; /* when did we switched time accounting */

/* last values read from cpu when sending ooq msg to scheduler */
	u64_t cpu_last_tsc;
	u64_t cpu_last_idle;


	char fpu_presence; /* whether the cpu has FPU or not */
	struct proc * fpu_owner; /* who owns the FPU of the local cpu */
	char fpu_saved; /* the memory of fpu_owner has its FPU state (idle()) */

/*
 * Accounting of each kernel entry and exit. These values change at each trap,
 * thus they must not be in a cache line that another CPU uses.
 */
	struct proc *kbill_kcall; /* the process that made the kernel call or */
	struct proc *kbill_ipc; /* the IPC call: it pays for the kernel time */
	struct proc *kbill_payer; /* the client whose call ended in this entry,
				     or NULL: it pays in place of the server */
	u64_t tsc_per_state[MINIX_CPUSTATES]; /* cycles in each CP_ state */
	u64_t kernel_ticks; /* cycles in the kernel */
	u64_t kernel_unbilled; /* the part of them that the KERNEL process does
				  not have yet (context_stop()) */
	u64_t bkl_ticks; /* cycles of the waits for the big kernel lock */
	unsigned bkl_tries; /* the waits for the lock, and how many of them */
	unsigned bkl_succ; /* found the lock free */
/*
 * The time stamps of a hold of the big kernel lock (the KTR_EV_HOLD event):
 * BKL_MARK_LOCK when the CPU takes the lock, BKL_MARK_CALL when do_ipc()
 * starts, BKL_MARK_SWITCH when switch_to_user() starts, BKL_MARK_FINISH when
 * it has prepared the process.
 */
#define BKL_MARK_LOCK	0
#define BKL_MARK_SWITCH	1
#define BKL_MARK_FINISH	2
#define BKL_MARK_CALL	3
	u64_t bkl_mark[4];

} __aligned(CPULOCAL_ALIGN) __cpu_local_vars CPULOCAL_ARRAY;

#endif /* __ASSEMBLY__ */

#endif /* __CPULOCALS_H__ */
