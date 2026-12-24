/* This file contains essentially all of the process and message handling.
 * Together with "mpx.s" it forms the lowest layer of the MINIX kernel.
 * There is one entry point from the outside:
 *
 *   sys_call: 	      a system call, i.e., the kernel is trapped with an INT
 *
 * Changes:
 *   Aug 19, 2005     rewrote scheduling code  (Jorrit N. Herder)
 *   Jul 25, 2005     rewrote system call handling  (Jorrit N. Herder)
 *   May 26, 2005     rewrote message passing functions  (Jorrit N. Herder)
 *   May 24, 2005     new notification system call  (Jorrit N. Herder)
 *   Oct 28, 2004     nonblocking send and receive calls  (Jorrit N. Herder)
 *
 * The code here is critical to make everything work and is important for the
 * overall performance of the system. A large fraction of the code deals with
 * list manipulation. To make this both easy to understand and fast to execute 
 * pointer pointers are used throughout the code. Pointer pointers prevent
 * exceptions for the head or tail of a linked list. 
 *
 *  node_t *queue, *new_node;	// assume these as global variables
 *  node_t **xpp = &queue; 	// get pointer pointer to head of queue 
 *  while (*xpp != NULL) 	// find last pointer of the linked list
 *      xpp = &(*xpp)->next;	// get pointer to next pointer 
 *  *xpp = new_node;		// now replace the end (the NULL pointer) 
 *  new_node->next = NULL;	// and mark the new end of the list
 * 
 * For example, when adding a new node to the end of the list, one normally 
 * makes an exception for an empty list and looks up the end of the list for 
 * nonempty lists. As shown above, this is not required with pointer pointers.
 */

#include <stddef.h>
#include <signal.h>
#include <assert.h>
#include <string.h>

#include "vm.h"
#include "clock.h"
#include "spinlock.h"
#include "arch_proto.h"
#include "dtrace.h"

#include <minix/syslib.h>

/* Scheduling and message passing functions */
static void idle(void);
static void lwpctl_switch(struct proc *p);
/**
 * Made public for use in clock.c (for user-space scheduling)
static int mini_send(struct proc *caller_ptr, endpoint_t dst_e, message
	*m_ptr, int flags);
*/
static int mini_receive(struct proc *caller_ptr, endpoint_t src,
	message *m_buff_usr, int flags);
static int end_pagefault(struct proc *caller_ptr, struct proc *p);
static void ipc_seq_add(struct proc *p, endpoint_t from, int call);
static int mini_senda(struct proc *caller_ptr, asynmsg_t *table, size_t
	size);
static int deadlock(int function, register struct proc *caller,
	endpoint_t src_dst_e);
static int try_async(struct proc *dst_ptr, struct proc *into_ptr);
static int mini_pool_receive(struct proc *caller_ptr, message *m_buff_usr);
static struct proc *pool_pick(struct proc *leader, struct proc *sender,
	endpoint_t src_e, int cpu);
static struct proc **pool_find(struct proc *leader, unsigned cpu);
static void pool_add(struct proc *t);
static endpoint_t queued_src(struct proc *sender);
static void rwait_add(struct proc *t);
static struct proc *rwait_pick(struct proc *leader, endpoint_t src_e,
	const struct proc *server);
static int is_thread_request(const struct proc *sender);
static int try_one(endpoint_t receive_e, struct proc *src_ptr,
	struct proc *dst_ptr, struct proc *into_ptr);
static struct proc * pick_proc(void);
static void enqueue_head(struct proc *rp);
static int is_client(const struct proc *rp);
static void donate(struct proc *caller, struct proc *server);
static void end_requests(struct proc *server, struct proc *client);
static void donate_request(struct proc *sender, struct proc *receiver);
static int has_requests(const struct proc *rp);
static void drop_requests(struct proc *rp);
static void end_request(struct donation *d);
#ifdef CONFIG_SMP
static void follow_server(struct proc *caller, struct proc *server);
static void return_home(struct proc *p);
static void pool_follow(struct proc *t, unsigned cpu);
static void push_ready(struct proc *p);
static int idle_push_wanted(struct proc *next);
static void idle_push(struct proc *next);
static void set_cpu(struct proc *p, unsigned cpu);
static void move_ready(struct proc *p, unsigned cpu);
static int idle_steal(void);
#endif

/* all idles share the same idle_priv structure */
static struct priv idle_priv;

static void set_idle_name(char * name, int n)
{
        int i, c;
        int p_z = 0;

        if (n > 999) 
                n = 999; 

        name[0] = 'i'; 
        name[1] = 'd'; 
        name[2] = 'l'; 
        name[3] = 'e'; 

        for (i = 4, c = 100; c > 0; c /= 10) {
                int digit;

                digit = n / c;  
                n -= digit * c;  

                if (p_z || digit != 0 || c == 1) {
                        p_z = 1;
                        name[i++] = '0' + digit;
                }   
        }    

        name[i] = '\0';

}


#define PICK_ANY	1
#define PICK_HIGHERONLY	2

#define BuildNotifyMessage(m_ptr, src, dst_ptr) \
	memset((m_ptr), 0, sizeof(*(m_ptr)));				\
	(m_ptr)->m_type = NOTIFY_MESSAGE;				\
	(m_ptr)->m_notify.timestamp = get_current_ticks();		\
	switch (src) {							\
	case HARDWARE:							\
		(m_ptr)->m_notify.interrupts =			\
			priv(dst_ptr)->s_int_pending;			\
		priv(dst_ptr)->s_int_pending = 0;			\
		break;							\
	case SYSTEM:							\
		memcpy(&(m_ptr)->m_notify.sigset,			\
			&priv(dst_ptr)->s_sig_pending,			\
			sizeof(sigset_t));				\
		sigemptyset(&priv(dst_ptr)->s_sig_pending);		\
		break;							\
	}

static message m_notify_buff = { 0, NOTIFY_MESSAGE };

void proc_init(void)
{
	struct proc * rp;
	struct priv *sp;
	int i;

	/* Clear the process table. Announce each slot as empty and set up
	 * mappings for proc_addr() and proc_nr() macros. Do the same for the
	 * table with privilege structures for the system processes. 
	 */
	for (rp = BEG_PROC_ADDR, i = -NR_TASKS; rp < END_PROC_ADDR; ++rp, ++i) {
		rp->p_rts_flags = RTS_SLOT_FREE;/* initialize free slot */
		rp->p_magic = PMAGIC;
		rp->p_nr = i;			/* proc number from ptr */
		rp->p_endpoint = _ENDPOINT(0, rp->p_nr); /* generation no. 0 */
		rp->p_scheduler = NULL;		/* no user space scheduler */
		rp->p_priority = 0;		/* no priority */
		rp->p_quantum_size_ms = 0;	/* no quantum size */

		/* arch-specific initialization */
		arch_proc_reset(rp);
	}
	for (sp = BEG_PRIV_ADDR, i = 0; sp < END_PRIV_ADDR; ++sp, ++i) {
		sp->s_proc_nr = NONE;		/* initialize as free */
		sp->s_leader = NONE;		/* not a thread */
		sp->s_iopl = FALSE;		/* no port instructions */
		sp->s_id = (sys_id_t) i;	/* priv structure index */
		ppriv_addr[i] = sp;		/* priv ptr from number */
		sp->s_sig_mgr = NONE;		/* clear signal managers */
		sp->s_bak_sig_mgr = NONE;
	}

	priv_top = BEG_PRIV_ADDR;

	idle_priv.s_flags = IDL_F;
	/* initialize IDLE structures for every CPU */
	for (i = 0; i < CONFIG_MAX_CPUS; i++) {
		struct proc * ip = get_cpu_var_ptr(i, idle_proc);
		ip->p_endpoint = IDLE;
		ip->p_priv = &idle_priv;
		/* must not let idle ever get scheduled */
		ip->p_rts_flags |= RTS_PROC_STOP;
		set_idle_name(ip->p_name, i);
	}
}

static void switch_address_space_idle(void)
{
#ifdef CONFIG_SMP
	/*
	 * currently we bet that VM is always alive and its pages available so
	 * when the CPU wakes up the kernel is mapped and no surprises happen.
	 * This is only a problem if more than 1 cpus are available
	 */
	switch_address_space(proc_addr(VM_PROC_NR));
#endif
}

/*===========================================================================*
 *				idle					     * 
 *===========================================================================*/
/*===========================================================================*
 *				lwpctl_switch				     *
 *===========================================================================*/
static void lwpctl_switch(struct proc *p)
{
/* Process 'p' (NULL: none) runs next on this CPU. Write the CPU in the
 * lwpctl structure of a user process that starts to run, and
 * LWPCTL_CPU_NONE in the structure of the one that stops. libpthread
 * reads this: a thread that waits for a lock spins only while the owner of
 * the lock runs. A kernel task or a system process has no structure.
 */
	struct proc *old;

	if (p != NULL && (proc_nr(p) < 0 || proc_nr(p) >= NR_PROCS))
		p = NULL;
	old = get_cpulocal_var(lwpctl_proc);
	if (old == p)
		return;
	if (old != NULL)
		klwpctl[proc_nr(old)].lc_curcpu = LWPCTL_CPU_NONE;
	if (p != NULL) {
		klwpctl[proc_nr(p)].lc_pctr++;
		klwpctl[proc_nr(p)].lc_curcpu = cpuid;
	}
	get_cpulocal_var(lwpctl_proc) = p;
}

/*===========================================================================*
 *				lwpctl_clear				     *
 *===========================================================================*/
void lwpctl_clear(struct proc *p)
{
/* Process 'p' ends: no CPU has it in the lwpctl structure of its slot. */
	unsigned int cpu;

	if (proc_nr(p) < 0 || proc_nr(p) >= NR_PROCS)
		return;
	for (cpu = 0; cpu < CONFIG_MAX_CPUS; cpu++)
		if (get_cpu_var(cpu, lwpctl_proc) == p)
			get_cpu_var(cpu, lwpctl_proc) = NULL;
	klwpctl[proc_nr(p)].lc_curcpu = LWPCTL_CPU_NONE;
	klwpctl[proc_nr(p)].lc_pctr = 0;
}

/*
 * Halt the CPU until an interrupt comes. The interrupt handler takes the big
 * kernel lock for the idle CPU (see context_stop_idle()). But halt_cpu() can
 * also return with no interrupt. Then the CPU does not hold the lock, and it
 * must not continue in the kernel: it halts again.
 */
static void idle_halt(void)
{
#ifdef CONFIG_SMP
	do {
		halt_cpu();
	} while (get_cpulocal_var(cpu_is_idle));
#else
	halt_cpu();
#endif
}

/*
 * Save the FPU state of the FPU owner before this CPU halts. The owner keeps
 * the FPU. Another CPU that needs the state (a fork, a signal, a move to
 * another CPU) then reads the memory, and does not have to wake this CPU up
 * with an IPI. The state in memory is good until the owner runs again: then
 * switch_to_user() clears fpu_saved.
 */
static void idle_save_fpu(void)
{
	struct proc *owner = get_cpulocal_var(fpu_owner);

	if (owner == NULL || get_cpulocal_var(fpu_saved))
		return;
	disable_fpu_exception();
	save_local_fpu(owner, TRUE /*retain*/);
	get_cpulocal_var(fpu_saved) = 1;
}

static void idle(void)
{
	struct proc * p;
	unsigned idle_ticks = 0;

	/* This function is called whenever there is no work to do.
	 * Halt the CPU, and measure how many timestamp counter ticks are
	 * spent not doing anything. This allows test setups to measure
	 * the CPU utilization of certain workloads with high precision.
	 */

	p = get_cpulocal_var(proc_ptr) = get_cpulocal_var_ptr(idle_proc);
	if (priv(p)->s_flags & BILLABLE)
		get_cpulocal_var(bill_ptr) = p;

	switch_address_space_idle();

#ifdef CONFIG_SMP
	idle_save_fpu();
	get_cpulocal_var(cpu_is_idle) = 1;
#else
	idle_ticks = clock_idle_start();
#endif

	KTR(KTRC_SCHED, KTR_EV_IDLE, 0, 0, 0, 0);

	/* start accounting for the idle time; release the big kernel lock */
	context_stop(proc_addr(KERNEL));

#ifdef CONFIG_SMP
	/*
	 * Poll for work before the timer changes: most idle times are short
	 * when processes call servers on other CPUs, and each access to the
	 * timer is a VM exit in a virtual machine. A timer interrupt that
	 * comes in the poll waits until the poll ends.
	 */
	if (smp_idle_poll()) {
		/* A CPU gave work to this CPU: continue as after an
		 * interrupt, with the big kernel lock.
		 */
		context_stop_idle();
		return;
	}
	if (cpuid == bsp_cpu_id) {
		/* The kernel timers can change while the CPU polls. */
		BKL_LOCK();
		idle_ticks = clock_idle_start();
		BKL_UNLOCK();
	}
#endif
	get_cpulocal_var(idle_timer_set) = 1;

	/*
	 * The timer is a register of this CPU: set it without the big kernel
	 * lock, because the access can be slow (a VM exit in a virtual
	 * machine). Interrupts stay disabled until the CPU halts.
	 */
#ifdef CONFIG_SMP
	/* we don't need to keep time on APs as it is handled on the BSP */
	if (cpuid != bsp_cpu_id)
		arch_timer_cancel();
	else
#endif
	if (idle_ticks != 0)
		arch_idle_timer_set(idle_ticks);
	else {
		/* If the timer has expired while in kernel we must rearm it
		 * before we go to sleep.
		 */
		restart_local_timer();
	}
#if !SPROFILE
	idle_halt();
#else
	if (!sprofiling)
		idle_halt();
	else {
		volatile int * v;

		v = get_cpulocal_var_ptr(idle_interrupted);
		interrupts_enable();
		while (!*v)
			arch_pause();
		interrupts_disable();
		*v = 0;
	}
#endif
	/*
	 * end of accounting for the idle task does not happen here, the kernel
	 * is handling stuff for quite a while before it gets back here!
	 */
}

/*===========================================================================*
 *                              vm_suspend                                *
 *===========================================================================*/
void vm_suspend(struct proc *caller, const struct proc *target,
        const vir_bytes linaddr, const vir_bytes len, const int type,
        const int writeflag)
{
        /* This range is not OK for this process. Set parameters
         * of the request and notify VM about the pending request.
         */
        assert(!RTS_ISSET(caller, RTS_VMREQUEST));
        assert(!RTS_ISSET(target, RTS_VMREQUEST));

        RTS_SET(caller, RTS_VMREQUEST);

        caller->p_vmrequest.req_type = VMPTYPE_CHECK;
        caller->p_vmrequest.target = target->p_endpoint;
        caller->p_vmrequest.params.check.start = linaddr;
        caller->p_vmrequest.params.check.length = len;
        caller->p_vmrequest.params.check.writeflag = writeflag;
        caller->p_vmrequest.type = type;

        /* Connect caller on vmrequest wait queue. */
        if(!(caller->p_vmrequest.nextrequestor = vmrequest))
                if(OK != send_sig(VM_PROC_NR, SIGKMEM))
                        panic("send_sig failed");
        vmrequest = caller;
}

/*===========================================================================*
 *                              delivermsg                                *
 *===========================================================================*/
static void delivermsg(struct proc *rp)
{
        assert(!RTS_ISSET(rp, RTS_VMREQUEST));
        assert(rp->p_misc_flags & MF_DELIVERMSG);
        assert(rp->p_delivermsg.m_source != NONE);

        if (copy_msg_to_user(&rp->p_delivermsg,
                                (message *) rp->p_delivermsg_vir)) {
#ifdef CONFIG_SMP
                /* VM must handle the fault: that needs exclusive mode. The
                 * loop of switch_to_user() tests the process again and
                 * calls this function again.
                 */
                if (bkl_is_shared()) {
                        bkl_upgrade();
                        return;
                }
#endif
                if((rp->p_misc_flags & MF_MSGFAILED) &&
                    rp->p_vmrequest.vmresult != OK) {
                        /* VM says that the process cannot use this address. */
                        printf("WARNING wrong user pointer 0x%08lx from "
                                "process %s / %d\n",
                                rp->p_delivermsg_vir,
                                rp->p_name,
                                rp->p_endpoint);
                        cause_sig(rp->p_nr, SIGSEGV);
                } else {
                        /* Ask VM to make the page usable. The page can be
                         * read-only again after the answer of VM, if a
                         * thread of the process forks: then ask again.
                         */
                        vm_suspend(rp, rp, rp->p_delivermsg_vir,
                                sizeof(message), VMSTYPE_DELIVERMSG, 1);
                        rp->p_misc_flags |= MF_MSGFAILED;
                }
        } else {
                /* Indicate message has been delivered; address is 'used'. */
                rp->p_delivermsg.m_source = NONE;
                rp->p_misc_flags &= ~(MF_DELIVERMSG|MF_MSGFAILED);

                if(!(rp->p_misc_flags & MF_CONTEXT_SET)) {
                        rp->p_reg.retreg = OK;
                }
        }
}

#ifdef CONFIG_SMP
/*
 * Tell if switch_to_user() can start in shared mode. It changes to exclusive
 * mode later if the next process needs more than the delivery of a message
 * (FAST_EXIT_UPGRADE()).
 */
static int fast_exit_ok(void)
{
  return !dtk_pending() && !smp_sched_pending();
}

/*
 * In switch_to_user(): if 'cond' is true in shared mode, change to exclusive
 * mode and start again. In the gap another CPU can change the state of this
 * CPU, thus all decisions must be made again.
 */
#define FAST_EXIT_UPGRADE(cond) do {					\
	if (bkl_is_shared() && (cond)) {				\
		bkl_upgrade();						\
		goto again;						\
	}								\
} while (0)
#else
#define FAST_EXIT_UPGRADE(cond) do { } while (0)
#endif

/*===========================================================================*
 *				switch_to_user				     * 
 *===========================================================================*/
void switch_to_user(void)
{
	/* This function is called an instant before proc_ptr is
	 * to be scheduled again.
	 */
	struct proc * p;

#ifdef CONFIG_SMP
	if (ktr_mask & KTRC_LOCK)
		read_tsc_64(get_cpulocal_var_ptr(bkl_mark[BKL_MARK_SWITCH]));
	if (bkl_is_shared() && !fast_exit_ok())
		bkl_upgrade();
again:
#endif

	/* The dtrace driver must read the probe records if a ring is half
	 * full: this can make the driver runnable. */
	FAST_EXIT_UPGRADE(dtk_pending());
	dtk_notify();

	p = get_cpulocal_var(proc_ptr);
	/*
	 * if the current process is still runnable check the misc flags and let
	 * it run unless it becomes not runnable in the meantime
	 */
	if (proc_is_runnable(p))
		goto check_misc_flags;
	/*
	 * if a process becomes not runnable while handling the misc flags, we
	 * need to pick a new one here and start from scratch. Also if the
	 * current process wasn't runnable, we pick a new one here
	 */
not_runnable_pick_new:
	if (proc_is_preempted(p)) {
		p->p_rts_flags &= ~RTS_PREEMPTED;
		if (proc_is_runnable(p)) {
			if (p->p_cpu_time_left)
				enqueue_head(p);
			else
				enqueue(p);
		}
	}

	/*
	 * if we have no process to run, set IDLE as the current process for
	 * time accounting and put the cpu in an idle state. After the next
	 * timer interrupt the execution resumes here and we can pick another
	 * process. If there is still nothing runnable we "schedule" IDLE again
	 */
	while (!(p = pick_proc())) {
		FAST_EXIT_UPGRADE(TRUE);
#ifdef CONFIG_SMP
		if (idle_steal())
			continue;
#endif
		lwpctl_switch(NULL);
		idle();
	}
#ifdef CONFIG_SMP
	if (idle_push_wanted(p)) {
		FAST_EXIT_UPGRADE(TRUE);
		idle_push(p);
	}
#endif

	/* update the global variable */
	get_cpulocal_var(proc_ptr) = p;

	switch_address_space(p);

check_misc_flags:

	assert(p);
	assert(proc_is_runnable(p));
	while (p->p_misc_flags &
		(MF_KCALL_RESUME | MF_DELIVERMSG |
		 MF_SC_DEFER | MF_SC_TRACE | MF_SC_ACTIVE)) {

		assert(proc_is_runnable(p));
		FAST_EXIT_UPGRADE(p->p_misc_flags & (MF_KCALL_RESUME |
		    MF_SC_DEFER | MF_SC_TRACE | MF_SC_ACTIVE | MF_SIG_DELAY));
		if (p->p_misc_flags & MF_KCALL_RESUME) {
			kernel_call_resume(p);
		}
		else if (p->p_misc_flags & MF_DELIVERMSG) {
			TRACE(VF_SCHEDULING, printf("delivering to %s / %d\n",
				p->p_name, p->p_endpoint););
			delivermsg(p);

			/* The process has the reply for which a stop with
			 * RC_DELAY_REPLY waited (do_runctl.c): inform the
			 * signal manager before the process runs.
			 */
			if ((p->p_misc_flags & MF_SIG_DELAY) &&
			    !(p->p_misc_flags & MF_DELIVERMSG) &&
			    !RTS_ISSET(p, RTS_SENDING))
				sig_delay_done(p);
		}
		else if (p->p_misc_flags & MF_SC_DEFER) {
			/* Perform the system call that we deferred earlier. */

			assert (!(p->p_misc_flags & MF_SC_ACTIVE));

			arch_do_syscall(p);

			/* If the process is stopped for signal delivery, and
			 * not blocked sending a message after the system call,
			 * inform PM.
			 */
			if ((p->p_misc_flags & MF_SIG_DELAY) &&
					!RTS_ISSET(p, RTS_SENDING))
				sig_delay_done(p);
		}
		else if (p->p_misc_flags & MF_SC_TRACE) {
			/* Trigger a system call leave event if this was a
			 * system call. We must do this after processing the
			 * other flags above, both for tracing correctness and
			 * to be able to use 'break'.
			 */
			if (!(p->p_misc_flags & MF_SC_ACTIVE))
				break;

			p->p_misc_flags &=
				~(MF_SC_TRACE | MF_SC_ACTIVE);

			/* Signal the "leave system call" event.
			 * Block the process.
			 */
			cause_sig(proc_nr(p), SIGTRAP);
		}
		else if (p->p_misc_flags & MF_SC_ACTIVE) {
			/* If MF_SC_ACTIVE was set, remove it now:
			 * we're leaving the system call.
			 */
			p->p_misc_flags &= ~MF_SC_ACTIVE;

			break;
		}

		/*
		 * the selected process might not be runnable anymore. We have
		 * to checkit and schedule another one
		 */
		if (!proc_is_runnable(p))
			goto not_runnable_pick_new;
	}
	/*
	 * check the quantum left before it runs again. We must do it only here
	 * as we are sure that a possible out-of-quantum message to the
	 * scheduler will not collide with the regular ipc
	 */
	if (!p->p_cpu_time_left) {
		FAST_EXIT_UPGRADE(TRUE);
		proc_no_time(p);
	}
	/*
	 * After handling the misc flags the selected process might not be
	 * runnable anymore. We have to checkit and schedule another one
	 */
	if (!proc_is_runnable(p))
		goto not_runnable_pick_new;

	TRACE(VF_SCHEDULING, printf("cpu %d starting %s / %d "
				"pc 0x%08x\n",
		cpuid, p->p_name, p->p_endpoint, p->p_reg.pc););
#if DEBUG_TRACE
	p->p_schedules++;
#endif

#ifdef CONFIG_SMP
	if (ktr_mask & KTRC_LOCK)
		read_tsc_64(get_cpulocal_var_ptr(bkl_mark[BKL_MARK_FINISH]));
#endif
	p = arch_finish_switch_to_user();
	/* In shared mode another CPU can charge time to the process at the same
	 * time (context_stop()). */
	assert(p->p_cpu_time_left || bkl_is_shared());
	lwpctl_switch(p);

	/* The owner of the FPU can change its FPU state from here on. Another
	 * CPU can read fpu_saved as soon as this CPU releases the big kernel
	 * lock.
	 */
	if (get_cpulocal_var(fpu_owner) == p)
		get_cpulocal_var(fpu_saved) = 0;

	context_stop(proc_addr(KERNEL));

	/* If the process isn't the owner of FPU, enable the FPU exception */
	if (get_cpulocal_var(fpu_owner) != p)
		enable_fpu_exception();
	else
		disable_fpu_exception();

	/* If MF_CONTEXT_SET is set, don't clobber process state within
	 * the kernel. The next kernel entry is OK again though.
	 */
	p->p_misc_flags &= ~MF_CONTEXT_SET;

#if defined(__i386__) || defined(__x86_64__)
  	assert(p->p_seg.p_cr3 != 0);
#elif defined(__arm__)
	assert(p->p_seg.p_ttbr != 0);
#endif
#ifdef CONFIG_SMP
	if (get_cpulocal_var(tlb_flush_pending)) {
		get_cpulocal_var(tlb_flush_pending) = 0;
		refresh_tlb();
	}
#endif
	
	restart_local_timer();

	KTR(KTRC_SCHED, KTR_EV_SWITCH, p->p_endpoint, 0, 0, 0);

	/*
	 * restore_user_context() carries out the actual mode switch from kernel
	 * to userspace. This function does not return
	 */
	restore_user_context(p);
	NOT_REACHABLE;
}

/*
 * handler for all synchronous IPC calls
 */
#ifdef CONFIG_SMP
/*
 * IPC affinity.
 *
 * The system processes run on the boot CPU, and the scheduler puts the user
 * processes on the other CPUs. Thus each call of a user process to a server
 * crosses CPUs: an IPI wakes the CPU of the server, and an IPI wakes the CPU
 * of the caller for the reply. Each wake-up of an idle CPU and each IPI is
 * expensive, most of all in a virtual machine.
 *
 * Thus a user process that waits for the reply of a server on an other CPU
 * goes to the CPU of the server, if no other user process uses that CPU.
 * Then the reply and the next calls stay on one CPU. Each CPU takes at most
 * one such process (its guest): a guest that waits for a server does not
 * run, but it uses the CPU of the server for most of its time. A guest that
 * made no call to a server for GUEST_IDLE_TICKS (for example a shell that
 * waits for its command) does not use the CPU, and an other process can
 * become the guest. When the process
 * becomes ready on a CPU that is not its home CPU (the CPU that the
 * scheduler gave it), and an other user process uses that CPU, the process
 * goes back to its home CPU. Thus user processes stay in parallel.
 *
 * The boot option no_ipc_affinity=1 disables this.
 */

static int is_user_proc(struct proc *p)
{
	return !(priv(p)->s_flags & SYS_PROC);
}

/* The user process that IPC affinity moved to each CPU, or NONE, and the
 * time of its last call to a server on that CPU.
 */
#define GUEST_IDLE_TICKS	2
static endpoint_t cpu_guest[CONFIG_MAX_CPUS];
static clock_t cpu_guest_call[CONFIG_MAX_CPUS];

/*
 * Tell if a user process other than p is the guest of cpu, and is still on
 * cpu.
 */
static int cpu_has_other_guest(unsigned cpu, struct proc *p)
{
	endpoint_t e = cpu_guest[cpu];
	struct proc *g;

	if (e == NONE || e == p->p_endpoint || !isokprocn(_ENDPOINT_P(e)))
		return FALSE;
	g = proc_addr(_ENDPOINT_P(e));
	return g->p_endpoint == e && !isemptyp(g) && is_user_proc(g) &&
	    g->p_cpu == cpu && g->p_home_cpu != cpu &&
	    get_monotonic() - cpu_guest_call[cpu] <= GUEST_IDLE_TICKS;
}

/*
 * Move the user process p, which does not run, to cpu. The CPU of p is this CPU,
 * or it does not have the FPU state of p: thus the big kernel lock stays with
 * this CPU, and p does not become ready during the move.
 */
static void move_guest(struct proc *p, unsigned cpu)
{
	assert(!proc_is_runnable(p));
	assert(p->p_cpu == cpuid || !smp_cpu_has_context(p));
	leave_cpu_fpu(p);
	p->p_cpu = cpu;
	if (cpu != p->p_home_cpu) {
		cpu_guest[cpu] = p->p_endpoint;
		cpu_guest_call[cpu] = get_monotonic();
	}
}

/*
 * Tell if a user process other than p runs on cpu or is ready on it. A
 * current process that is not runnable blocked in this kernel entry: it
 * does not run.
 */
static int cpu_has_other_user(unsigned cpu, struct proc *p)
{
	struct proc *q = get_cpu_var(cpu, proc_ptr);
	struct proc **head = get_cpu_var(cpu, run_q_head);
	int i;

	if (q != NULL && q != p && is_user_proc(q) && proc_is_runnable(q))
		return TRUE;
	for (i = 0; i < NR_SCHED_QUEUES; i++)
		for (q = head[i]; q != NULL; q = q->p_nextready)
			if (q != p && is_user_proc(q))
				return TRUE;
	return FALSE;
}

/*
 * Save the FPU state of p from the FPU of the CPU of p, if that CPU has it,
 * and release the FPU. Then p can run on an other CPU. The caller holds the
 * big kernel lock, and p does not run.
 */
void leave_cpu_fpu(struct proc *p)
{
	if (get_cpu_var(p->p_cpu, fpu_owner) != p)
		return;
	if (p->p_cpu == cpuid) {
		disable_fpu_exception();
		save_local_fpu(p, FALSE /*retain*/);
		release_fpu(p);
	} else if (get_cpu_var(p->p_cpu, fpu_saved)) {
		release_fpu(p);
	} else {
		smp_schedule_cpu_stop(p);
		smp_schedule_cpu_go(p);
	}
}

/*
 * The caller sent a request to server with SENDREC, and waits for the reply.
 * The caller is the current process of this CPU.
 */
static void follow_server(struct proc *caller, struct proc *server)
{
	unsigned cpu = server->p_cpu;

	if (cpu_guest[caller->p_cpu] == caller->p_endpoint)
		cpu_guest_call[caller->p_cpu] = get_monotonic();
	if (config_no_ipc_affinity || cpu == caller->p_cpu ||
	    proc_is_runnable(caller) || !is_user_proc(caller) ||
	    iskernelp(server) || is_user_proc(server) ||
	    cpu_has_other_user(cpu, caller) ||
	    cpu_has_other_guest(cpu, caller))
		return;
	assert(caller->p_cpu == cpuid);
	move_guest(caller, cpu);
}

/*
 * The current process of this CPU parks, and in the same call unparks the
 * parked thread p: the CPU passes from one thread to the other, as for a
 * SENDREC. Move p to this CPU if no other user process wants it. Then the
 * CPU of p does not have to wake up for each hand-off.
 *
 * If the CPU of p still has the FPU state of p, p stays there: a request to that
 * CPU releases the big kernel lock during the wait, and then the park of p can
 * end. An idle CPU has no such state (idle_save_fpu()).
 */
void park_follow(struct proc *p)
{
	assert(RTS_ISSET(p, RTS_PARKED));

	if (config_no_ipc_affinity || p->p_cpu == cpuid ||
	    smp_cpu_has_context(p) ||
	    !is_user_proc(p) || cpu_has_other_user(cpuid, p) ||
	    cpu_has_other_guest(cpuid, p))
		return;
	move_guest(p, cpuid);
}

/* p becomes ready on a CPU that is not its home CPU. */
static void return_home(struct proc *p)
{
	unsigned cpu = p->p_cpu;

	/* The CPU of p must not use the context of p. */
	if (!is_user_proc(p) || get_cpu_var(cpu, proc_ptr) == p ||
	    (get_cpu_var(cpu, fpu_owner) == p && cpu != cpuid))
		return;
	if (!cpu_has_other_user(cpu, p) || !cpu_is_ready(p->p_home_cpu))
		return;
	leave_cpu_fpu(p);
	p->p_cpu = p->p_home_cpu;
}

/*
 * Idle push.
 *
 * A process that is ready on a CPU waits while that CPU runs a process with a
 * higher priority. For example, VM has one thread: during a fork(2) of a large
 * process it uses its CPU for milliseconds, and a thread of PM with a call of
 * a user process on that CPU waits for all of that time. When a different CPU
 * is idle, such a process goes to that CPU: when it becomes ready
 * (push_ready()), when its CPU picks a different process (idle_push()), and
 * when the other CPU becomes idle (idle_steal()).
 *
 * Only user processes and threads of a receive pool move: they can run on
 * each CPU. A user process goes back to its home CPU when it becomes ready
 * again and no other user process uses that CPU (return_home()). The boot
 * option no_idle_push=1 disables this.
 */

/* Tell if cpu is idle and has no ready process: it can take one. */
static int cpu_can_take(unsigned cpu)
{
	struct proc **head = get_cpu_var(cpu, run_q_head);
	int q;

	if (cpu == cpuid || !cpu_is_ready(cpu) ||
	    !get_cpu_var(cpu, cpu_is_idle))
		return FALSE;
	for (q = 0; q < NR_SCHED_QUEUES; q++)
		if (head[q] != NULL)
			return FALSE;
	return TRUE;
}

/*
 * Tell if p can move to a different CPU now. A thread of a receive pool moves
 * only while it does a call for a client (it has a donation): a thread without
 * a call stays on its CPU, where it waits for the calls of that CPU. A new
 * thread thus starts on the CPU that SCHED gave it.
 */
static int can_push(struct proc *p)
{
	struct proc *leader;

	if (iskernelp(p) || p == get_cpulocal_var_ptr(idle_proc))
		return FALSE;
	if (is_user_proc(p))
		return TRUE;
	leader = priv_leader(p);
	return leader != p && (leader->p_misc_flags & MF_POOL_LEADER) &&
	    p->p_donations != NULL;
}

/*
 * Process p becomes ready on its CPU, and that CPU runs a process with a
 * higher priority. Move p to an idle CPU if there is one, and if p can leave
 * its CPU now: the CPU does not use the context of p. The caller holds the big
 * kernel lock in exclusive mode, and p is in no run queue.
 */
static void push_ready(struct proc *p)
{
	unsigned old = p->p_cpu, cpu;
	struct proc *cur = get_cpu_var(old, proc_ptr);

	if (config_no_idle_push || cur == NULL || cur == p ||
	    !proc_is_runnable(cur) || cur->p_priority >= p->p_priority ||
	    !can_push(p))
		return;
	if (old != cpuid && (cur == p ||
	    (get_cpu_var(old, fpu_owner) == p && !get_cpu_var(old, fpu_saved))))
		return;
	for (cpu = 0; cpu < ncpus; cpu++)
		if (cpu_can_take(cpu))
			break;
	if (cpu == ncpus)
		return;
	KTR(KTRC_SCHED, KTR_EV_PUSH, p->p_endpoint, cpu, p->p_priority, 1);
	set_cpu(p, cpu);
}

/*
 * Tell if a process other than next is ready on this CPU, and a different
 * CPU can take it. The caller can hold the big kernel lock in shared mode.
 */
static int idle_push_wanted(struct proc *next)
{
	struct proc **head = get_cpulocal_var(run_q_head);
	unsigned cpu;
	int q, waiting = FALSE;

	if (config_no_idle_push)
		return FALSE;
	for (q = 0; q < NR_SCHED_QUEUES && !waiting; q++)
		waiting = head[q] != NULL &&
		    (head[q] != next || head[q]->p_nextready != NULL);
	if (!waiting)
		return FALSE;
	for (cpu = 0; cpu < ncpus; cpu++)
		if (cpu_can_take(cpu))
			return TRUE;
	return FALSE;
}

/*
 * Move the ready processes of this CPU other than next to idle CPUs, the
 * process with the highest priority first, one process for each idle CPU. The
 * caller holds the big kernel lock in exclusive mode.
 */
static void idle_push(struct proc *next)
{
	struct proc **head = get_cpulocal_var(run_q_head), *p, *n;
	unsigned cpu = 0;
	int q;

	assert(!bkl_is_shared());
	for (q = 0; q < NR_SCHED_QUEUES; q++) {
		for (p = head[q]; p != NULL; p = n) {
			n = p->p_nextready;
			if (p == next || !can_push(p))
				continue;
			while (cpu < ncpus && !cpu_can_take(cpu))
				cpu++;
			if (cpu == ncpus)
				return;
			KTR(KTRC_SCHED, KTR_EV_PUSH, p->p_endpoint, cpu, q, 0);
			move_ready(p, cpu);
		}
	}
}

/* Give p, which is in no run queue, the CPU cpu. */
static void set_cpu(struct proc *p, unsigned cpu)
{
	leave_cpu_fpu(p);
	if (is_user_proc(p))
		p->p_cpu = cpu;
	else {
		pool_move(p, cpu);
		p->p_home_cpu = cpu;
	}
}

/*
 * Move p, which is in a run queue, to the run queue of cpu. The caller holds
 * the big kernel lock in exclusive mode, and the CPU of p does not use the
 * context of p.
 */
static void move_ready(struct proc *p, unsigned cpu)
{
	RTS_SET(p, RTS_CPU_STOP);	/* dequeue() */
	set_cpu(p, cpu);
	RTS_UNSET(p, RTS_CPU_STOP);	/* enqueue() */
}

/*
 * This CPU has no ready process. Take the ready process with the highest
 * priority that waits on a different CPU while that CPU runs a different
 * process, and that can move (can_push()). A process whose FPU state is only
 * in the FPU of its CPU stays: a request to that CPU would release the big
 * kernel lock while this CPU is between two states. Return TRUE if this CPU
 * took a process. A CPU can become idle just after a different CPU did its
 * checks for an idle push: this CPU then takes the work itself. The caller
 * holds the big kernel lock in exclusive mode.
 */
static int idle_steal(void)
{
	struct proc *p, *cur, *best = NULL;
	unsigned cpu;
	int q, best_q = NR_SCHED_QUEUES;

	assert(!bkl_is_shared());
	if (config_no_idle_push)
		return FALSE;
	for (cpu = 0; cpu < ncpus; cpu++) {
		if (cpu == cpuid || !cpu_is_ready(cpu) ||
		    get_cpu_var(cpu, cpu_is_idle))
			continue;
		cur = get_cpu_var(cpu, proc_ptr);
		if (cur == NULL)
			continue;
		for (q = 0; q < best_q; q++) {
			for (p = get_cpu_var(cpu, run_q_head)[q]; p != NULL;
			    p = p->p_nextready) {
				if (p == cur || !can_push(p) ||
				    (get_cpu_var(cpu, fpu_owner) == p &&
				    !get_cpu_var(cpu, fpu_saved)))
					continue;
				best = p;
				best_q = q;
				break;
			}
		}
	}
	if (best == NULL)
		return FALSE;
	KTR(KTRC_SCHED, KTR_EV_PUSH, best->p_endpoint, cpuid, best_q, 2);
	/* As in idle(): the process that stopped on this CPU is not current,
	 * and enqueue() must not preempt it.
	 */
	get_cpulocal_var(proc_ptr) = get_cpulocal_var_ptr(idle_proc);
	move_ready(best, cpuid);
	return TRUE;
}
#endif /* CONFIG_SMP */

static int do_sync_ipc(struct proc * caller_ptr, /* who made the call */
			int call_nr,	/* system call number and flags */
			endpoint_t src_dst_e,	/* src or dst of the call */
			message *m_ptr)	/* users pointer to a message */
{
  int result;					/* the system call's result */
  int src_dst_p;				/* Process slot number */
  char *callname;

  /* Check destination. RECEIVE is the only call that accepts ANY (in addition
   * to a real endpoint). The other calls (SEND, SENDREC, and NOTIFY) require an
   * endpoint to corresponds to a process. In addition, it is necessary to check
   * whether a process is allowed to send to a given destination.
   */
  assert(call_nr != SENDA);

  /* Only allow non-negative call_nr values less than 32 */
  if (call_nr < 0 || call_nr > IPCNO_HIGHEST || call_nr >= 32
      || !(callname = ipc_call_names[call_nr])) {
#if DEBUG_ENABLE_IPC_WARNINGS
      printf("sys_call: trap %d not allowed, caller %d, src_dst %d\n", 
          call_nr, proc_nr(caller_ptr), src_dst_e);
#endif
	return(ETRAPDENIED);		/* trap denied by mask or kernel */
  }

  if (src_dst_e == ANY)
  {
	if (call_nr != RECEIVE && call_nr != POOLRECV)
	{
#if 0
		printf("sys_call: %s by %d with bad endpoint %d\n", 
			callname,
			proc_nr(caller_ptr), src_dst_e);
#endif
		return EINVAL;
	}
	src_dst_p = (int) src_dst_e;
  }
  else
  {
	/* Require a valid source and/or destination process. */
	if(!isokendpt(src_dst_e, &src_dst_p)) {
#if 0
		printf("sys_call: %s by %d with bad endpoint %d\n", 
			callname,
			proc_nr(caller_ptr), src_dst_e);
#endif
		return EDEADSRCDST;
	}

	/* If the call is to send to a process, i.e., for SEND, SENDNB,
	 * SENDREC or NOTIFY, verify that the caller is allowed to send to
	 * the given destination. 
	 */
	if (call_nr != RECEIVE && call_nr != POOLRECV)
	{
		/* A thread of a LEADER_IPC service sends as its leader, with
		 * the send mask of the leader.
		 */
		if (!may_send_to(ipc_proc(caller_ptr), src_dst_p)) {
#if DEBUG_ENABLE_IPC_WARNINGS
			printf(
			"sys_call: ipc mask denied %s from %d to %d\n",
				callname,
				caller_ptr->p_endpoint, src_dst_e);
#endif
			return(ECALLDENIED);	/* call denied by ipc mask */
		}
	}
  }

  /* Check if the process has privileges for the requested call. Calls to the 
   * kernel may only be SENDREC, because tasks always reply and may not block 
   * if the caller doesn't do receive(). 
   */
  if (!(priv(caller_ptr)->s_trap_mask & (1 << call_nr))) {
#if DEBUG_ENABLE_IPC_WARNINGS
      printf("sys_call: %s not allowed, caller %d, src_dst %d\n", 
          callname, proc_nr(caller_ptr), src_dst_p);
#endif
	return(ETRAPDENIED);		/* trap denied by mask or kernel */
  }

  if (call_nr != SENDREC && call_nr != RECEIVE && call_nr != POOLRECV &&
      iskerneln(src_dst_p)) {
#if DEBUG_ENABLE_IPC_WARNINGS
      printf("sys_call: trap %s not allowed, caller %d, src_dst %d\n",
           callname, proc_nr(caller_ptr), src_dst_e);
#endif
	return(ETRAPDENIED);		/* trap denied by mask or kernel */
  }

  /* Only POOLRECV receives for the leader. */
  caller_ptr->p_misc_flags &= ~MF_POOL_RECV;

  /* Only a SENDREC waits for a reply. An earlier SENDREC can have failed after
   * it set the flag. mini_send() takes a message of a caller with the flag as
   * a request, and does not give it to a process that waits for a reply.
   */
  if (call_nr != SENDREC)
	caller_ptr->p_misc_flags &= ~MF_REPLY_PEND;

  switch(call_nr) {
  case SENDREC:
	/* A flag is set so that notifications cannot interrupt SENDREC. */
	caller_ptr->p_misc_flags |= MF_REPLY_PEND;
	/* fall through */
  case SEND:			
	result = mini_send(caller_ptr, src_dst_e, m_ptr, 0);
	if (call_nr == SEND || result != OK)
		break;				/* done, or SEND failed */
	/* The reply of a LEADER_IPC thread comes to its leader. */
	if (ipc_proc(caller_ptr) != caller_ptr)
		rwait_add(caller_ptr);
	/* fall through for SENDREC */
  case RECEIVE:			
	if (call_nr == RECEIVE)
		IPC_STATUS_CLEAR(caller_ptr);  /* clear IPC status code */
	result = mini_receive(caller_ptr, src_dst_e, m_ptr, 0);
#ifdef CONFIG_SMP
	/* Follow the slot that does the work: a thread of the receive pool
	 * of the server gets the donation of the caller.
	 */
	if (call_nr == SENDREC && result == OK)
		follow_server(caller_ptr, caller_ptr->p_call.d_to != NULL ?
		    caller_ptr->p_call.d_to : proc_addr(src_dst_p));
#endif
	break;
  case REPLYREC:
	/* The reply to a caller and the receive of the next request, in one
	 * kernel call. If the send fails, the call does not receive: the
	 * process then knows that the error comes from the send.
	 */
	IPC_STATUS_CLEAR(caller_ptr);
	result = mini_send(caller_ptr, src_dst_e, m_ptr, NON_BLOCKING);
	if (result == OK)
		result = mini_receive(caller_ptr, ANY, m_ptr, 0);
	break;
  case NOTIFY:
	result = mini_notify(caller_ptr, src_dst_e);
	break;
  case SENDNB:
        result = mini_send(caller_ptr, src_dst_e, m_ptr, NON_BLOCKING);
        break;
  case POOLRECV:
	if (src_dst_e != ANY)
		return EINVAL;
	IPC_STATUS_CLEAR(caller_ptr);
	result = mini_pool_receive(caller_ptr, m_ptr);
	break;
  case POOLREPLYREC:
	/* The reply of a pool thread and the receive of its next request,
	 * in one kernel call. The reply comes from the leader, as with
	 * POOLSENDNB. If the send fails, the call does not receive. The
	 * receive returns no error that the send can return (EINTR).
	 */
	if (priv_leader(caller_ptr) == caller_ptr)
		return EPERM;			/* not a thread of a service */
	IPC_STATUS_CLEAR(caller_ptr);
	result = mini_send(caller_ptr, src_dst_e, m_ptr,
	    NON_BLOCKING | FROM_POOL);
	if (result == OK)
		result = mini_pool_receive(caller_ptr, m_ptr);
	break;
  case FAULTREC:
	/* VM ends the page fault of a process and receives its next
	 * message, in one kernel call (the work of VMCTL_CLEAR_PAGEFAULT and
	 * of RECEIVE, or of POOLRECV for a thread of VM). If the end fails,
	 * the call does not receive.
	 */
	IPC_STATUS_CLEAR(caller_ptr);
	result = end_pagefault(caller_ptr, proc_addr(src_dst_p));
	if (result != OK)
		break;
	if (priv_leader(caller_ptr) == caller_ptr)
		result = mini_receive(caller_ptr, ANY, m_ptr, 0);
	else
		result = mini_pool_receive(caller_ptr, m_ptr);
	break;
  case POOLSENDNB:
	if (priv_leader(caller_ptr) == caller_ptr)
		return EPERM;			/* not a thread of a service */
	result = mini_send(caller_ptr, src_dst_e, m_ptr,
	    NON_BLOCKING | FROM_POOL);
	break;
  default:
	result = EBADCALL;			/* illegal system call */
  }

  /* Now, return the result of the system call to the caller. */
  return(result);
}

#ifdef CONFIG_SMP
/*===========================================================================*
 *				IPC fast path				     *
 *===========================================================================*/
/*
 * The common message hand-offs run with the big kernel lock in shared mode
 * (docs/ipc-without-bkl.md). Other CPUs can run the same code at the same
 * time, but no CPU runs the slow path. Thus:
 *
 * - A CPU changes only the processes whose p_cpu is this CPU, its run queue
 *   and its list of pool threads (pool_waiting). p_cpu changes only in
 *   exclusive mode, thus no other CPU changes them, and they need no lock.
 * - A CPU can read the leader of a service on a different CPU, but only fields
 *   that change in exclusive mode, or of which each value is correct.
 *
 * Before the fast path changes state, it can bail out: then do_ipc() changes
 * to exclusive mode and runs the slow path from the start.
 */
static int is_group(const struct proc *rp);
static void add_donation(struct donation *d, struct proc *from,
	struct proc *to, int request);
static void remove_donation(struct donation *d);

/* The flags of a caller with which the fast path does not run. */
#define FAST_MF_BAIL	(MF_SC_TRACE | MF_SC_DEFER | MF_SC_ACTIVE | \
	MF_SIG_DELAY | MF_DELIVERMSG | MF_KCALL_RESUME | MF_REPLY_PEND | \
	MF_SENDING_FROM_KERNEL | MF_MSGFAILED | MF_CONTEXT_SET)

/*
 * Do the checks of do_sync_ipc() for a send of 'caller' to 'dst_e' with call
 * 'call_nr'. Return FALSE if a check fails: the slow path then returns the
 * error.
 */
static int fast_may_send(struct proc *caller, int call_nr, endpoint_t dst_e,
	int *dst_p)
{
  if (dst_e == ANY || !isokendpt(dst_e, dst_p) || iskerneln(*dst_p))
	return FALSE;
  if (!may_send_to(ipc_proc(caller), *dst_p))
	return FALSE;
  return (priv(caller)->s_trap_mask & (1 << call_nr)) != 0;
}

/*
 * Tell if 'p' can take part in a fast path: it is on this CPU and the kernel
 * does not stop it. A process that becomes runnable must also be at home:
 * enqueue() sends a guest back to its home CPU (return_home()).
 */
static int fast_local(const struct proc *p, int to_run)
{
  return p->p_cpu == cpuid && (!to_run || p->p_home_cpu == cpuid) &&
	!(p->p_rts_flags & ~RTS_RECEIVING);
}

/*
 * Tell if a donation of priority 'prio' to 'to' changes no priority. The
 * threads of a LEADER_IPC service count the donations in their leader, which
 * can be on a different CPU: the fast path does not do such a donation.
 */
static int fast_add_quiet(struct proc *to, int prio)
{
  if (prio >= ipc_proc(to)->p_base_priority)
	return TRUE;
  return !is_group(to) && (to->p_donors[prio] != 0 || prio >= to->p_priority);
}

/* Tell if the end of donation 'd' changes no priority. */
static int fast_remove_quiet(const struct donation *d)
{
  const struct proc *to = d->d_to;

  if (!d->d_counted)
	return TRUE;
  return !is_group(to) && (to->p_donors[(int) d->d_prio] != 1 ||
	d->d_prio != to->p_priority);
}

/*
 * Tell if a bit is set in 'map'. has_pending_asend() can change the flags of
 * a sender, thus the fast path reads the map itself.
 */
static int fast_map_any(sys_map_t *map)
{
  int id;

  for (id = 0; id < NR_PRIV_USED; id += BITCHUNK_BITS)
	if (get_sys_bits(*map, id) != 0)
		return TRUE;
  return FALSE;
}

/* Tell if a message waits for 'p' that a receive from ANY takes first. */
static int fast_receive_waits(struct proc *p)
{
  return p->p_caller_q != NULL ||
	fast_map_any(&priv(p)->s_notify_pending) ||
	fast_map_any(&priv(p)->s_asyn_pending);
}

/*
 * Tell if 'client' has an asynchronous request to 'server' (a donation of
 * end_requests()). 'server' is on this CPU.
 */
static int fast_has_request(const struct proc *client,
	const struct proc *server)
{
  const struct donation *d;

  if (client->p_requests == 0)
	return FALSE;
  for (d = server->p_donations; d != NULL; d = d->d_next)
	if (d->d_request && d->d_from == client)
		return TRUE;
  return FALSE;
}

/*
 * Tell if a thread of 'dst' waits for a reply from 'caller': it takes the
 * message of the caller first (rwait_pick()). Only the slow path changes the
 * list and these threads, thus the fast path can read them.
 */
static int fast_reply_waits(const struct proc *dst, const struct proc *caller)
{
  const struct proc *t;

  for (t = dst->p_reply_waiting; t != NULL; t = t->p_rwait_next)
	if (t->p_getfrom_e == caller->p_endpoint)
		return TRUE;
  return FALSE;
}

/*
 * Find the process that takes a message of 'caller' to 'dst': the thread of the
 * pool of 'dst' that waits on this CPU, with its link in the list of the pool
 * in *link, or 'dst' itself if it has no pool. Return NULL if the slow path must
 * select a thread or do the hand-off.
 */
static struct proc *fast_receiver(struct proc *caller, struct proc *dst,
	struct proc ***link)
{
  struct proc *t = dst, **pp = NULL;

  if (dst->p_misc_flags & MF_POOL_LEADER) {
	pp = pool_find(dst, cpuid);
	if ((t = *pp) == NULL || (t->p_misc_flags & (MF_POOL_RECV |
	    MF_POOL_LISTED)) != (MF_POOL_RECV | MF_POOL_LISTED) ||
	    t->p_getfrom_e != ANY)
		return NULL;
  }
  if (!fast_local(t, TRUE) || t->p_rts_flags != RTS_RECEIVING ||
      (t->p_misc_flags & MF_DELIVERMSG) || t->p_call.d_to != NULL ||
      priv(t)->s_ipcf != NULL ||
      (t->p_getfrom_e != ANY && t->p_getfrom_e != caller->p_endpoint) ||
      !fast_add_quiet(t, caller->p_priority))
	return NULL;
  *link = pp;
  return t;
}

/*
 * Give the message in t->p_delivermsg to 't', which fast_receiver() found, and
 * make it runnable: the hand-off of mini_send(). The caller waits for the work.
 */
static void fast_deliver(struct proc *caller, struct proc *t,
	struct proc **link, int call)
{
  if (link != NULL) {
	*link = t->p_pool_next;
	t->p_pool_next = NULL;
	t->p_misc_flags &= ~(MF_POOL_LISTED | MF_POOL_RECV);
  }
  t->p_delivermsg.m_source = caller->p_endpoint;
  t->p_misc_flags |= MF_DELIVERMSG;
  IPC_STATUS_ADD_CALL(t, call);
  ipc_seq_add(t, t->p_getfrom_e, call);
  t->p_misc_flags &= ~MF_REPLY_PEND;
  add_donation(&caller->p_call, caller, t, FALSE);
  RTS_UNSET(t, RTS_RECEIVING);
  dtk_message(DTK_IPC_SEND, caller, caller, t,
      t->p_delivermsg.m_type, call);
  dtk_message(DTK_IPC_RECEIVE, t, caller, t,
      t->p_delivermsg.m_type, call);
}

/*
 * Tell if the next receive of pool thread 't' only blocks: nothing waits for it
 * or for its leader, and no donation of a request ends (mini_pool_receive()).
 */
static int fast_pool_blocks(struct proc *t)
{
  struct proc *leader = priv_leader(t);

  return !fast_receive_waits(t) && leader->p_caller_q == NULL &&
	!fast_map_any(&priv(leader)->s_asyn_pending) &&
	!has_requests(t) && !has_requests(leader);
}

/* The thread waits in its pool: the block of mini_pool_receive(). */
static void fast_pool_wait(struct proc *t, message *m_ptr)
{
  t->p_delivermsg_vir = (vir_bytes) m_ptr;
  t->p_getfrom_e = ANY;
  pool_add(t);
  RTS_SET(t, RTS_RECEIVING);
}

/*
 * SENDREC of a user process to a server whose receive pool has a thread
 * that waits on this CPU, or to a server that waits itself. On success
 * return TRUE and set *result.
 */
static int fast_sendrec(struct proc *caller, endpoint_t dst_e, message *m_ptr,
	int *result)
{
  struct proc *dst, *t, **link;
  int dst_p;

  if (priv_leader(caller) != caller || ipc_proc(caller) != caller ||
      !fast_local(caller, FALSE) || caller->p_call.d_to != NULL ||
      !fast_may_send(caller, SENDREC, dst_e, &dst_p))
	return FALSE;
  dst = proc_addr(dst_p);
  if (priv_leader(dst) != dst || dst == caller)
	return FALSE;

  /* The caller then waits for the reply: nothing may wait for it, and the
   * chain of waits of the destination cannot come back to it (deadlock()).
   * The message ends the requests of the destination to the caller
   * (end_requests()): the slow path does that.
   */
  if (fast_has_request(dst, caller) || (dst->p_rts_flags & RTS_NO_ENDPOINT) ||
      caller->p_caller_q != NULL ||
      get_sys_bit(priv(caller)->s_asyn_pending, nr_to_id(dst_p)) ||
      (P_BLOCKEDON(dst) != NONE && P_BLOCKEDON(dst) != ANY))
	return FALSE;

  if (fast_reply_waits(dst, caller) ||
      (t = fast_receiver(caller, dst, &link)) == NULL)
	return FALSE;

  if (copy_msg_from_user(m_ptr, &t->p_delivermsg))
	return FALSE;

  /* From here the call cannot fail. */
  caller->p_misc_flags &= ~MF_POOL_RECV;
  caller->p_misc_flags |= MF_REPLY_PEND;
  fast_deliver(caller, t, link, SENDREC);

  /* The caller waits for the reply: the block of mini_receive(). */
  caller->p_delivermsg_vir = (vir_bytes) m_ptr;
  caller->p_getfrom_e = dst_e;
  RTS_SET(caller, RTS_RECEIVING);
  if (cpu_guest[cpuid] == caller->p_endpoint)
	cpu_guest_call[cpuid] = get_monotonic();

  *result = OK;
  return TRUE;
}

/*
 * POOLREPLYREC of a thread of a receive pool: the reply goes to a caller that
 * waits for it on this CPU, and the thread then waits for its next message.
 * On success return TRUE and set *result.
 */
static int fast_poolreplyrec(struct proc *t, endpoint_t dst_e, message *m_ptr,
	int *result)
{
  struct proc *leader = priv_leader(t), *src, *dst, *to;
  int dst_p;

  if (leader == t || !(leader->p_misc_flags & MF_POOL_LEADER) ||
      !fast_local(t, FALSE) || t->p_call.d_to != NULL ||
      t->p_park_flags != 0 || !fast_may_send(t, POOLREPLYREC, dst_e, &dst_p))
	return FALSE;
  dst = proc_addr(dst_p);
  src = leader;			/* the reply comes from the leader */
  if (priv_leader(dst) != dst || dst == leader || dst == t)
	return FALSE;

  /* The destination waits for exactly this reply (WILLRECEIVE()). */
  if (!fast_local(dst, TRUE) ||
      dst->p_rts_flags != RTS_RECEIVING ||
      dst->p_getfrom_e != src->p_endpoint ||
      (dst->p_misc_flags & MF_DELIVERMSG) || dst->p_requests != 0 ||
      dst->p_reply_waiting != NULL || (dst->p_misc_flags & MF_POOL_LEADER) ||
      priv(dst)->s_ipcf != NULL)
	return FALSE;

  /* The end of the SENDREC of the destination: its donation goes to a
   * thread of the service.
   */
  to = dst->p_call.d_to;
  if (to != NULL && (to->p_cpu != cpuid || !fast_remove_quiet(&dst->p_call)))
	return FALSE;

  if (!fast_pool_blocks(t))
	return FALSE;

  if (copy_msg_from_user(m_ptr, &dst->p_delivermsg))
	return FALSE;

  /* From here the call cannot fail. The reply of mini_send(). */
  t->p_misc_flags &= ~(MF_POOL_RECV | MF_REPLY_PEND);
  IPC_STATUS_CLEAR(t);
  dst->p_delivermsg.m_source = src->p_endpoint;
  dst->p_misc_flags |= MF_DELIVERMSG;
  IPC_STATUS_ADD_CALL(dst, SENDNB);
  dst->p_misc_flags &= ~MF_REPLY_PEND;
  if (to != NULL)
	remove_donation(&dst->p_call);
  RTS_UNSET(dst, RTS_RECEIVING);
  dtk_message(DTK_IPC_SEND, t, t, dst,
      dst->p_delivermsg.m_type, SENDNB);
  dtk_message(DTK_IPC_RECEIVE, dst, t, dst,
      dst->p_delivermsg.m_type, SENDNB);

  fast_pool_wait(t, m_ptr);

  *result = OK;
  return TRUE;
}

/*
 * Tell if a thread of the pool of 'leader' waits on this CPU, without the big
 * kernel lock. A different CPU can change the list at the same time
 * (pool_pick()), thus read each link only one time: a second read could give
 * NULL. A process slot always stays in memory, thus an old link does no harm:
 * the fast path does the test again with the lock.
 */
static int pool_may_wait(const struct proc *leader)
{
  struct proc *t;

  for (t = *(struct proc *volatile *) get_cpulocal_var_ptr(pool_waiting);
      t != NULL; t = *(struct proc *volatile *) &t->p_pool_next)
	if (priv_leader(t) == leader)
		return TRUE;
  return FALSE;
}

/*
 * Tell if a page fault of 'p' can use the fast path: a thread of VM waits on
 * this CPU. As ipc_may_fast(), for the entry of the exception.
 */
int pagefault_may_fast(struct proc *p)
{
  struct proc *vm = proc_addr(VM_PROC_NR);

  return config_ipc_fast && !(p->p_misc_flags & FAST_MF_BAIL) &&
	p->p_cpu == cpuid && (vm->p_misc_flags & MF_POOL_LEADER) &&
	pool_may_wait(vm);
}

/*
 * A page fault of process 'p': send message 'm' of the kernel to the thread of
 * VM that waits on this CPU. Return FALSE if the slow path must do it.
 */
int fast_pagefault(struct proc *p, const message *m)
{
  struct proc *vm = proc_addr(VM_PROC_NR), *t, **link;

  /* The message ends the requests of VM to the process (end_requests()). */
  if (!pagefault_may_fast(p) || !fast_local(p, FALSE) ||
      priv_leader(p) == vm || p->p_call.d_to != NULL ||
      fast_has_request(vm, p) || (vm->p_rts_flags & RTS_NO_ENDPOINT) ||
      fast_reply_waits(vm, p) || (t = fast_receiver(p, vm, &link)) == NULL)
	return FALSE;

  t->p_delivermsg = *m;
  IPC_STATUS_ADD_FLAGS(t, IPC_FLG_MSG_FROM_KERNEL);
  RTS_SET(p, RTS_PAGEFAULT);
  fast_deliver(p, t, link, SEND);
  KTR(KTRC_CALL, KTR_EV_FAST, FAULTREC, 1, 0, 0);
  return TRUE;
}

/*
 * FAULTREC of a thread of VM: the process with the page fault is on this CPU,
 * and the thread then waits for its next message. On success return TRUE and set
 * *result.
 */
static int fast_faultrec(struct proc *t, endpoint_t dst_e, message *m_ptr,
	int *result)
{
  struct proc *leader = priv_leader(t), *dst, *to;
  int dst_p;

  if (leader == t || leader->p_endpoint != VM_PROC_NR ||
      !(leader->p_misc_flags & MF_POOL_LEADER) || !fast_local(t, FALSE) ||
      t->p_call.d_to != NULL || t->p_park_flags != 0 ||
      !fast_may_send(t, FAULTREC, dst_e, &dst_p))
	return FALSE;
  dst = proc_addr(dst_p);

  /* The process waits only for the end of its page fault. */
  to = dst->p_call.d_to;
  if (dst->p_cpu != cpuid || dst->p_home_cpu != cpuid ||
      dst->p_rts_flags != RTS_PAGEFAULT ||
      (to != NULL && (to->p_cpu != cpuid ||
      !fast_remove_quiet(&dst->p_call))) || !fast_pool_blocks(t))
	return FALSE;

  t->p_misc_flags &= ~(MF_POOL_RECV | MF_REPLY_PEND);
  IPC_STATUS_CLEAR(t);
  if (to != NULL)
	remove_donation(&dst->p_call);
  RTS_UNSET(dst, RTS_PAGEFAULT);
  fast_pool_wait(t, m_ptr);

  *result = OK;
  return TRUE;
}

/*
 * Tell if IPC call 'call_nr' of 'caller' to 'e' can use the fast path. The
 * entry of the IPC trap takes shared mode only for such a call: for other
 * calls the change from shared mode to exclusive mode costs time. The test
 * reads the destination without the big kernel lock: the fast path does all
 * the checks again.
 */
int ipc_may_fast(struct proc *caller, int call_nr, endpoint_t e)
{
  struct proc *dst;
  int dst_p;

  if (!config_ipc_fast ||
      (call_nr != SENDREC && call_nr != POOLREPLYREC &&
      call_nr != FAULTREC) ||
      (caller->p_misc_flags & FAST_MF_BAIL) || caller->p_cpu != cpuid ||
      e == ANY || !isokendpt(e, &dst_p) || iskerneln(dst_p))
	return FALSE;
  dst = proc_addr(dst_p);
  if (call_nr == SENDREC && (dst->p_misc_flags & MF_POOL_LEADER))
	return pool_may_wait(dst);
  return dst->p_cpu == cpuid;
}

/*
 * Try the fast path for IPC call 'call_nr' of 'caller'. Return TRUE if it did
 * the call, with its result in *result.
 */
static int ipc_fast(struct proc *caller, int call_nr, endpoint_t e,
	message *m_ptr, int *result)
{
  if (caller->p_misc_flags & FAST_MF_BAIL)
	return FALSE;
  switch (call_nr) {
  case SENDREC:
	return fast_sendrec(caller, e, m_ptr, result);
  case POOLREPLYREC:
	return fast_poolreplyrec(caller, e, m_ptr, result);
  case FAULTREC:
	return fast_faultrec(caller, e, m_ptr, result);
  }
  return FALSE;
}
#endif /* CONFIG_SMP */

int do_ipc(reg_t r1, reg_t r2, reg_t r3)
{
  struct proc *const caller_ptr = get_cpulocal_var(proc_ptr);	/* get pointer to caller */
  int call_nr = (int) r1;
#ifdef CONFIG_SMP
  if (ktr_mask & KTRC_LOCK)
	read_tsc_64(get_cpulocal_var_ptr(bkl_mark[BKL_MARK_CALL]));
#endif

  assert(!RTS_ISSET(caller_ptr, RTS_SLOT_FREE));

  KTR(KTRC_CALL, KTR_EV_IPC, call_nr, caller_ptr->p_endpoint, (int) r2, 0);

  /* bill kernel time to this process. */
  get_cpulocal_var(kbill_ipc) = caller_ptr;

#ifdef CONFIG_SMP
  /* The IPC trap enters with the big kernel lock in shared mode. */
  if (bkl_is_shared()) {
	int result;

	if (ipc_fast(caller_ptr, call_nr, (endpoint_t) r2, (message *) r3,
	    &result)) {
		KTR(KTRC_CALL, KTR_EV_FAST, call_nr, 1, 0, 0);
		caller_ptr->p_accounting.ipc_sync++;
		return result;
	}
	KTR(KTRC_CALL, KTR_EV_FAST, call_nr, 0, 0, 0);
	bkl_upgrade();
  }
#endif

  /* A different CPU can stop the caller just before the caller enters the
   * kernel for this call (smp_sched_handler()). The CPU that stops the caller
   * then finds that the caller does not send, and the signal manager takes
   * the process as stopped before a call: it can make a signal frame and ask
   * VFS to end the calls of the process. A SENDREC that starts now gets to a
   * server that takes the process as stopped (PM stopped on an assert), and a
   * PARK stops the handler until an unpark. Thus keep such a call until the
   * process runs again (switch_to_user()), or until a signal frame
   * (do_sigsend()). Other calls do not wait, and run now.
   */
  if (RTS_ISSET(caller_ptr, RTS_PROC_STOP) &&
      (call_nr == SENDREC || call_nr == PARK) &&
      !(caller_ptr->p_misc_flags & (MF_SC_TRACE | MF_SC_DEFER))) {
	caller_ptr->p_misc_flags |= MF_SC_DEFER | MF_STOP_DEFER;
	caller_ptr->p_defer.r1 = r1;
	caller_ptr->p_defer.r2 = r2;
	caller_ptr->p_defer.r3 = r3;
	return caller_ptr->p_reg.retreg;
  }

  /* If this process is subject to system call tracing, handle that first. */
  if (caller_ptr->p_misc_flags & (MF_SC_TRACE | MF_SC_DEFER)) {
	/* Are we tracing this process, and is it the first sys_call entry? */
	if ((caller_ptr->p_misc_flags & (MF_SC_TRACE | MF_SC_DEFER)) ==
							MF_SC_TRACE) {
		/* We must notify the tracer before processing the actual
		 * system call. If we don't, the tracer could not obtain the
		 * input message. Postpone the entire system call.
		 */
		caller_ptr->p_misc_flags &= ~MF_SC_TRACE;
		assert(!(caller_ptr->p_misc_flags & MF_SC_DEFER));
		caller_ptr->p_misc_flags |= MF_SC_DEFER;
		caller_ptr->p_defer.r1 = r1;
		caller_ptr->p_defer.r2 = r2;
		caller_ptr->p_defer.r3 = r3;

		/* Signal the "enter system call" event. Block the process. */
		cause_sig(proc_nr(caller_ptr), SIGTRAP);

		/* Preserve the return register's value. */
		return caller_ptr->p_reg.retreg;
	}

	/* If the MF_SC_DEFER flag is set, the syscall is now being resumed. */
	caller_ptr->p_misc_flags &= ~(MF_SC_DEFER | MF_STOP_DEFER);

	assert (!(caller_ptr->p_misc_flags & MF_SC_ACTIVE));

	/* Set a flag to allow reliable tracing of leaving the system call. */
	caller_ptr->p_misc_flags |= MF_SC_ACTIVE;
  }

  if(caller_ptr->p_misc_flags & MF_DELIVERMSG) {
	panic("sys_call: MF_DELIVERMSG on for %s / %d\n",
		caller_ptr->p_name, caller_ptr->p_endpoint);
  }

  /* Now check if the call is known and try to perform the request. The only
   * system calls that exist in MINIX are sending and receiving messages.
   *   - SENDREC: combines SEND and RECEIVE in a single system call
   *   - SEND:    sender blocks until its message has been delivered
   *   - RECEIVE: receiver blocks until an acceptable message has arrived
   *   - NOTIFY:  asynchronous call; deliver notification or mark pending
   *   - REPLYREC: SENDNB to a process, then RECEIVE from ANY
   *   - POOLRECV, POOLSENDNB, POOLREPLYREC: the receive pool of a service
   *   - FAULTREC: VM ends a page fault, then RECEIVE from ANY
   *   - SENDA:   list of asynchronous send requests
   */
  switch(call_nr) {
  	case SENDREC:
  	case SEND:			
  	case RECEIVE:			
  	case NOTIFY:
  	case SENDNB:
  	case REPLYREC:
  	case POOLRECV:
  	case POOLSENDNB:
  	case POOLREPLYREC:
  	case FAULTREC:
  	{
  	    /* Process accounting for scheduling */
	    caller_ptr->p_accounting.ipc_sync++;

  	    return do_sync_ipc(caller_ptr, call_nr, (endpoint_t) r2,
			    (message *) r3);
  	}
  	case SENDA:
  	{
 	    /*
  	     * Get and check the size of the argument in bytes as it is a
  	     * table
  	     */
  	    size_t msg_size = (size_t) r2;
  
  	    /* Process accounting for scheduling */
	    caller_ptr->p_accounting.ipc_async++;
 
  	    /* Limit size to something reasonable. An arbitrary choice is 16
  	     * times the number of process table entries.
  	     */
  	    if (msg_size > 16*(NR_TASKS + NR_PROCS))
	        return EDOM;
  	    return mini_senda(caller_ptr, (asynmsg_t *) r3, msg_size);
  	}
  	case PARK:
	    caller_ptr->p_accounting.ipc_sync++;
	    return do_park(caller_ptr, (endpoint_t) r2, (vir_bytes) r3);
  	case UNPARK:
	    caller_ptr->p_accounting.ipc_sync++;
	    return do_unpark(caller_ptr, (endpoint_t) r2, (vir_bytes) r3);
  	case WAITADDR:
	    caller_ptr->p_accounting.ipc_sync++;
	    return do_waitaddr(caller_ptr, (vir_bytes) r3);
  	case WAKEADDR:
	    caller_ptr->p_accounting.ipc_sync++;
	    return do_wakeaddr(caller_ptr, (int) r2, (vir_bytes) r3);
  	case ADDRKEY:
	    return do_addrkey(caller_ptr, (vir_bytes) r3);
  	case MINIX_KERNINFO:
	{
		/* It might not be initialized yet. */
	  	if(!minix_kerninfo_user) {
			return EBADCALL;
		}

  		arch_set_secondary_ipc_return(caller_ptr, minix_kerninfo_user);
  		return OK;
	}
  	default:
	return EBADCALL;		/* illegal system call */
  }
}

/*===========================================================================*
 *				deadlock				     * 
 *===========================================================================*/
static int deadlock(
  int function,				/* trap number */
  register struct proc *cp,		/* pointer to caller */
  endpoint_t src_dst_e			/* src or dst process */
)
{
/* Check for deadlock. This can happen if 'caller_ptr' and 'src_dst' have
 * a cyclic dependency of blocking send and receive calls. The only cyclic 
 * dependency that is not fatal is if the caller and target directly SEND(REC)
 * and RECEIVE to each other. If a deadlock is found, the group size is 
 * returned. Otherwise zero is returned. 
 */
  register struct proc *xp;			/* process pointer */
  int group_size = 1;				/* start with only caller */
#if DEBUG_ENABLE_IPC_WARNINGS
  static struct proc *processes[NR_PROCS + NR_TASKS];
  processes[0] = cp;
#endif

  while (src_dst_e != ANY) { 			/* check while process nr */
      int src_dst_slot;
      okendpt(src_dst_e, &src_dst_slot);
      xp = proc_addr(src_dst_slot);		/* follow chain of processes */
      assert(proc_ptr_ok(xp));
      assert(!RTS_ISSET(xp, RTS_SLOT_FREE));
#if DEBUG_ENABLE_IPC_WARNINGS
      processes[group_size] = xp;
#endif
      group_size ++;				/* extra process in group */

      /* Check whether the last process in the chain has a dependency. If it 
       * has not, the cycle cannot be closed and we are done.
       */
      if((src_dst_e = P_BLOCKEDON(xp)) == NONE)
	return 0;

      /* Now check if there is a cyclic dependency. For group sizes of two,  
       * a combination of SEND(REC) and RECEIVE is not fatal. Larger groups
       * or other combinations indicate a deadlock.  
       */
      if (src_dst_e == cp->p_endpoint) {	/* possible deadlock */
	  if (group_size == 2) {		/* caller and src_dst */
	      /* The function number is magically converted to flags. */
	      if ((xp->p_rts_flags ^ (function << 2)) & RTS_SENDING) { 
	          return(0);			/* not a deadlock */
	      }
	  }
#if DEBUG_ENABLE_IPC_WARNINGS
	  {
		int i;
		printf("deadlock between these processes:\n");
		for(i = 0; i < group_size; i++) {
			printf(" %10s ", processes[i]->p_name);
		}
		printf("\n\n");
		for(i = 0; i < group_size; i++) {
			print_proc(processes[i]);
			proc_stacktrace(processes[i]);
		}
	  }
#endif
          return(group_size);			/* deadlock found */
      }
  }
  return(0);					/* not a deadlock */
}

/*===========================================================================*
 *				has_pending				     * 
 *===========================================================================*/
static int has_pending(sys_map_t *map, int src_p, int asynm)
{
/* Check to see if there is a pending message from the desired source
 * available.
 */

  int src_id, end = NR_PRIV_USED;
  sys_id_t id = NULL_PRIV_ID;
#ifdef CONFIG_SMP
  struct proc * p;
#endif

  /* Either check a specific bit in the mask map, or find the first bit set in
   * it (if any), depending on whether the receive was called on a specific
   * source endpoint.
   */
  if (src_p != ANY) {
	src_id = nr_to_id(src_p);
	if (get_sys_bit(*map, src_id)) {
#ifdef CONFIG_SMP
		p = proc_addr(id_to_nr(src_id));
		if (asynm && RTS_ISSET(p, RTS_VMINHIBIT))
			p->p_misc_flags |= MF_SENDA_VM_MISS;
		else
#endif
			id = src_id;
	}
  } else {
	/* Find a source with a pending message */
	for (src_id = 0; src_id < end; src_id += BITCHUNK_BITS) {
		if (get_sys_bits(*map, src_id) != 0) {
#ifdef CONFIG_SMP
			while (src_id < end) {
				while (!get_sys_bit(*map, src_id)) {
					if (src_id == end)
						goto quit_search;
					src_id++;
				}
				p = proc_addr(id_to_nr(src_id));
				/*
				 * We must not let kernel fiddle with pages of a
				 * process which are currently being changed by
				 * VM.  It is dangerous! So do not report such a
				 * process as having pending async messages.
				 * Skip it.
				 */
				if (asynm && RTS_ISSET(p, RTS_VMINHIBIT)) {
					p->p_misc_flags |= MF_SENDA_VM_MISS;
					src_id++;
				} else
					goto quit_search;
			}
#else
			while (!get_sys_bit(*map, src_id)) src_id++;
			goto quit_search;
#endif
		}
	}

quit_search:
	if (src_id < end)	/* Found one */
		id = src_id;
  }

  return(id);
}

/*===========================================================================*
 *				has_pending_notify			     *
 *===========================================================================*/
int has_pending_notify(struct proc * caller, int src_p)
{
	sys_map_t * map = &priv(caller)->s_notify_pending;
	return has_pending(map, src_p, 0);
}

/*===========================================================================*
 *				has_pending_asend			     *
 *===========================================================================*/
int has_pending_asend(struct proc * caller, int src_p)
{
	sys_map_t * map = &priv(caller)->s_asyn_pending;
	return has_pending(map, src_p, 1);
}

/*===========================================================================*
 *				unset_notify_pending			     *
 *===========================================================================*/
void unset_notify_pending(struct proc * caller, int src_p)
{
	sys_map_t * map = &priv(caller)->s_notify_pending;
	unset_sys_bit(*map, src_p);
}

/*===========================================================================*
 *				mini_send				     * 
 *===========================================================================*/
int mini_send(
  register struct proc *caller_ptr,	/* who is trying to send a message? */
  endpoint_t dst_e,			/* to whom is message being sent? */
  message *m_ptr,			/* pointer to message buffer */
  const int flags
)
{
/* Send a message from 'caller_ptr' to 'dst'. If 'dst' is blocked waiting
 * for this message, copy the message to it and unblock 'dst'. If 'dst' is
 * not waiting at all, or is waiting for another source, queue 'caller_ptr'.
 */
  register struct proc *dst_ptr;
  register struct proc **xpp;
  struct proc *pool_ptr, *src_ptr;
  endpoint_t src_e;
  int dst_p, request;
  dst_p = _ENDPOINT_P(dst_e);
  dst_ptr = proc_addr(dst_p);

  if (RTS_ISSET(dst_ptr, RTS_NO_ENDPOINT))
  {
	return EDEADSRCDST;
  }

  /* A thread of a receive pool can send as its leader (POOLSENDNB); a
   * thread of a LEADER_IPC service always does. A message that the kernel
   * sends for a thread (a page fault, the end of a quantum) is about that
   * thread, thus it comes from the thread.
   */
  if (flags & FROM_KERNEL)
	src_ptr = caller_ptr;
  else if (flags & FROM_POOL)
	src_ptr = priv_leader(caller_ptr);
  else
	src_ptr = ipc_proc(caller_ptr);
  src_e = src_ptr->p_endpoint;

  /* The message answers the requests of the destination. A thread of a
   * receive pool got the donations of the requests that it received.
   */
  end_requests(src_ptr, dst_ptr);
  if (caller_ptr != src_ptr)
	end_requests(caller_ptr, dst_ptr);

  /* A thread of the destination that waits for a reply from the sender
   * takes the message, but not the message of a SENDREC: that is a request.
   * Else a thread of the receive pool of the destination that waits takes it,
   * if the destination does not wait for exactly this sender.
   */
  request = !(flags & FROM_KERNEL) &&
	(caller_ptr->p_misc_flags & MF_REPLY_PEND);
  if ((!request &&
      (pool_ptr = rwait_pick(dst_ptr, src_e, caller_ptr)) != NULL) ||
      (pool_ptr = pool_pick(dst_ptr, caller_ptr, src_e,
      caller_ptr->p_cpu)) != NULL)
	dst_ptr = pool_ptr;
#ifdef CONFIG_SMP
  if (request && pool_ptr != NULL)
	pool_follow(pool_ptr, caller_ptr->p_cpu);
#endif

  /* Check if 'dst' is blocked waiting for this message. The destination's 
   * RTS_SENDING flag may be set when its SENDREC call blocked while sending.  
   */
  if (WILLRECEIVE(src_e, dst_ptr, (vir_bytes)m_ptr, NULL) &&
      !(request && (dst_ptr->p_misc_flags & MF_REPLY_PEND) &&
      is_thread_request(caller_ptr))) {
	int call;
	/* Destination is indeed waiting for this message. */
	assert(!(dst_ptr->p_misc_flags & MF_DELIVERMSG));	

	if (!(flags & FROM_KERNEL)) {
		if(copy_msg_from_user(m_ptr, &dst_ptr->p_delivermsg)) {
			if (pool_ptr != NULL)
				pool_add(pool_ptr);
			return EFAULT;
		}
	} else {
		dst_ptr->p_delivermsg = *m_ptr;
		IPC_STATUS_ADD_FLAGS(dst_ptr, IPC_FLG_MSG_FROM_KERNEL);
	}

	dst_ptr->p_delivermsg.m_source = src_e;
	dst_ptr->p_misc_flags |= MF_DELIVERMSG;

	call = (caller_ptr->p_misc_flags & MF_REPLY_PEND ? SENDREC
		: (flags & NON_BLOCKING ? SENDNB : SEND));
	IPC_STATUS_ADD_CALL(dst_ptr, call);
	ipc_seq_add(dst_ptr, dst_ptr->p_getfrom_e, call);

	if (dst_ptr->p_misc_flags & MF_REPLY_PEND)
		dst_ptr->p_misc_flags &= ~MF_REPLY_PEND;

	/* The message ends a SENDREC of the destination, or starts a SENDREC
	 * or a page fault of the caller.
	 */
	end_donation(dst_ptr);
	if (is_client(caller_ptr))
		donate(caller_ptr, dst_ptr);

	RTS_UNSET(dst_ptr, RTS_RECEIVING);

#if DEBUG_IPC_HOOK
	hook_ipc_msgsend(&dst_ptr->p_delivermsg, caller_ptr, dst_ptr);
	hook_ipc_msgrecv(&dst_ptr->p_delivermsg, caller_ptr, dst_ptr);
#endif
	dtk_message(DTK_IPC_SEND, caller_ptr, caller_ptr, dst_ptr,
	    dst_ptr->p_delivermsg.m_type, call);
	dtk_message(DTK_IPC_RECEIVE, dst_ptr, caller_ptr, dst_ptr,
	    dst_ptr->p_delivermsg.m_type, call);
  } else {
	if(flags & NON_BLOCKING) {
		return(ENOTREADY);
	}

	/* Check for a possible deadlock before actually blocking. */
	if (deadlock(SEND, caller_ptr, dst_e)) {
		return(ELOCKED);
	}

	/* Destination is not waiting.  Block and dequeue caller. */
	if (!(flags & FROM_KERNEL)) {
		if(copy_msg_from_user(m_ptr, &caller_ptr->p_sendmsg))
			return EFAULT;
	} else {
		caller_ptr->p_sendmsg = *m_ptr;
		/*
		 * we need to remember that this message is from kernel so we
		 * can set the delivery status flags when the message is
		 * actually delivered
		 */
		caller_ptr->p_misc_flags |= MF_SENDING_FROM_KERNEL;
	}

	RTS_SET(caller_ptr, RTS_SENDING);
	caller_ptr->p_sendto_e = dst_e;

	/* Process is now blocked.  Put in on the destination's queue. */
	assert(caller_ptr->p_q_link == NULL);
	xpp = &dst_ptr->p_caller_q;		/* find end of list */
	while (*xpp) xpp = &(*xpp)->p_q_link;	
	*xpp = caller_ptr;			/* add caller to end */

	/* The server runs with the priority of the caller also while the
	 * caller waits in the queue.
	 */
	if (is_client(caller_ptr))
		donate(caller_ptr, dst_ptr);

#if DEBUG_IPC_HOOK
	hook_ipc_msgsend(&caller_ptr->p_sendmsg, caller_ptr, dst_ptr);
#endif
	dtk_message(DTK_IPC_SEND, caller_ptr, caller_ptr, dst_ptr,
	    caller_ptr->p_sendmsg.m_type,
	    (caller_ptr->p_misc_flags & MF_REPLY_PEND) ? SENDREC : SEND);
  }
  return(OK);
}

/*
 * Tell if the message that 'sender' sends or waits to send is a request of a
 * thread of a LEADER_IPC service. The message has the endpoint of the leader:
 * a process that waits for a reply from the leader must not take it as the
 * reply.
 */
static int is_thread_request(const struct proc *sender)
{
  return (sender->p_misc_flags & (MF_REPLY_PEND | MF_SENDING_FROM_KERNEL)) ==
	MF_REPLY_PEND && ipc_proc((struct proc *) sender) != sender;
}

/*===========================================================================*
 *				mini_receive				     * 
 *===========================================================================*/
static int mini_receive(struct proc * caller_ptr,
			endpoint_t src_e, /* which message source is wanted */
			message * m_buff_usr, /* pointer to message buffer */
			const int flags)
{
/* A process or task wants to get a message.  If a message is already queued,
 * acquire it and deblock the sender.  If no message from the desired source
 * is available block the caller.
 */
  register struct proc **xpp;
  int r, src_id, found, src_proc_nr, src_p;
  endpoint_t sender_e;

  assert(!(caller_ptr->p_misc_flags & MF_DELIVERMSG));

  /* This is where we want our message. */
  caller_ptr->p_delivermsg_vir = (vir_bytes) m_buff_usr;

  if(src_e == ANY) src_p = ANY;
  else
  {
	okendpt(src_e, &src_p);
	if (RTS_ISSET(proc_addr(src_p), RTS_NO_ENDPOINT))
	{
		return EDEADSRCDST;
	}
  }


  /* Check to see if a message from desired source is already available.  The
   * caller's RTS_SENDING flag may be set if SENDREC couldn't send. If it is
   * set, the process should be blocked.
   */
  if (!RTS_ISSET(caller_ptr, RTS_SENDING)) {

    /* Check if there are pending notifications, except for SENDREC. */
    if (! (caller_ptr->p_misc_flags & MF_REPLY_PEND)) {

	/* Check for pending notifications */
        src_id = has_pending_notify(caller_ptr, src_p);
        found = src_id != NULL_PRIV_ID;
        if(found) {
            src_proc_nr = id_to_nr(src_id);		/* get source proc */
            sender_e = proc_addr(src_proc_nr)->p_endpoint;
        }

        if (found && CANRECEIVE(src_e, sender_e, caller_ptr, 0,
          &m_notify_buff)) {

#if DEBUG_ENABLE_IPC_WARNINGS
	    if(src_proc_nr == NONE) {
		printf("mini_receive: sending notify from NONE\n");
	    }
#endif
	    assert(src_proc_nr != NONE);
            unset_notify_pending(caller_ptr, src_id);	/* no longer pending */

            /* Found a suitable source, deliver the notification message. */
	    assert(!(caller_ptr->p_misc_flags & MF_DELIVERMSG));	
	    assert(src_e == ANY || sender_e == src_e);

	    /* assemble message */
	    BuildNotifyMessage(&caller_ptr->p_delivermsg, src_proc_nr, caller_ptr);
	    caller_ptr->p_delivermsg.m_source = sender_e;
	    caller_ptr->p_misc_flags |= MF_DELIVERMSG;

	    IPC_STATUS_ADD_CALL(caller_ptr, NOTIFY);
	    ipc_seq_add(caller_ptr, src_e, NOTIFY);
	    DTK_PROBE(DTK_IPC_RECEIVE, caller_ptr, sender_e,
		ipc_proc(caller_ptr)->p_endpoint,
		caller_ptr->p_delivermsg.m_type, NOTIFY, 0);

	    goto receive_done;
        }
    }

    /* Check for pending asynchronous messages */
    if (has_pending_asend(caller_ptr, src_p) != NULL_PRIV_ID) {
        if (src_p != ANY)
		r = try_one(src_e, proc_addr(src_p), caller_ptr, caller_ptr);
        else
        	r = try_async(caller_ptr, caller_ptr);

	if (r == OK) {
            IPC_STATUS_ADD_CALL(caller_ptr, SENDA);
            ipc_seq_add(caller_ptr, src_e, SENDA);
            goto receive_done;
        }
    }

    /* Check caller queue. Use pointer pointers to keep code simple. */
    xpp = &caller_ptr->p_caller_q;
    while (*xpp) {
	struct proc * sender = *xpp;
	endpoint_t sender_e = queued_src(sender);

        if (CANRECEIVE(src_e, sender_e, caller_ptr, 0, &sender->p_sendmsg) &&
	    !((caller_ptr->p_misc_flags & MF_REPLY_PEND) &&
	    is_thread_request(sender))) {
            int call;
	    assert(!RTS_ISSET(sender, RTS_SLOT_FREE));
	    assert(!RTS_ISSET(sender, RTS_NO_ENDPOINT));

	    /* Found acceptable message. Copy it and update status. */
  	    assert(!(caller_ptr->p_misc_flags & MF_DELIVERMSG));
	    caller_ptr->p_delivermsg = sender->p_sendmsg;
	    caller_ptr->p_delivermsg.m_source = sender_e;
	    caller_ptr->p_misc_flags |= MF_DELIVERMSG;
	    RTS_UNSET(sender, RTS_SENDING);

	    call = (sender->p_misc_flags & MF_REPLY_PEND ? SENDREC : SEND);
	    IPC_STATUS_ADD_CALL(caller_ptr, call);
	    ipc_seq_add(caller_ptr, src_e, call);

	    /*
	     * if the message is originally from the kernel on behalf of this
	     * process, we must send the status flags accordingly
	     */
	    if (sender->p_misc_flags & MF_SENDING_FROM_KERNEL) {
		IPC_STATUS_ADD_FLAGS(caller_ptr, IPC_FLG_MSG_FROM_KERNEL);
		/* we can clean the flag now, not need anymore */
		sender->p_misc_flags &= ~MF_SENDING_FROM_KERNEL;
	    }
	    if (sender->p_misc_flags & MF_SIG_DELAY)
		sig_delay_done(sender);

#if DEBUG_IPC_HOOK
            hook_ipc_msgrecv(&caller_ptr->p_delivermsg, *xpp, caller_ptr);
#endif
	    dtk_message(DTK_IPC_RECEIVE, caller_ptr, sender, caller_ptr,
		caller_ptr->p_delivermsg.m_type, call);
		
            *xpp = sender->p_q_link;		/* remove from queue */
	    sender->p_q_link = NULL;
	    goto receive_done;
	}
	xpp = &sender->p_q_link;		/* proceed to next */
    }
  }

  /* No suitable message is available or the caller couldn't send in SENDREC. 
   * Block the process trying to receive, unless the flags tell otherwise.
   */
  if ( ! (flags & NON_BLOCKING)) {
      /* Check for a possible deadlock before actually blocking. */
      if (deadlock(RECEIVE, caller_ptr, src_e)) {
          return(ELOCKED);
      }

      /* The leader of a receive pool is done with its requests, as a thread
       * in mini_pool_receive().
       */
      if (src_e == ANY && (caller_ptr->p_misc_flags & MF_POOL_LEADER))
	drop_requests(caller_ptr);

      caller_ptr->p_getfrom_e = src_e;		
      RTS_SET(caller_ptr, RTS_RECEIVING);
      return(OK);
  } else {
	return(ENOTREADY);
  }

receive_done:
  if (caller_ptr->p_misc_flags & MF_REPLY_PEND)
	  caller_ptr->p_misc_flags &= ~MF_REPLY_PEND;
  end_donation(caller_ptr);
  return OK;
}

/*
 * VM ends the page fault of process 'p' (FAULTREC): 'p' can run again.
 */
static int end_pagefault(struct proc *caller_ptr, struct proc *p)
{
  if (priv_leader(caller_ptr)->p_endpoint != VM_PROC_NR)
	return EPERM;
  if (!RTS_ISSET(p, RTS_PAGEFAULT))
	return EINVAL;
  end_donation(p);
  RTS_UNSET(p, RTS_PAGEFAULT);
  return OK;
}

/*
 * Add the delivery number of a message to the IPC status of 'p' (see
 * IPC_STATUS_SEQ()). 'call' is the IPC call that sent the message. Only a
 * receive from ANY by the leader or a thread of a LEADER_IPC service gets a
 * number: the threads receive on different CPUs, and the service must handle
 * the messages of one sender in the order in which the kernel gave them.
 *
 * A notification has no place in this order, because it has no data: it gets
 * the number of the message before it. Only the leader receives
 * notifications. If they had a place, all later messages would wait until the
 * CPU of the leader runs the leader.
 */
static void ipc_seq_add(struct proc *p, endpoint_t from, int call)
{
  struct proc *leader;

  if (from != ANY || (p->p_misc_flags & MF_REPLY_PEND) || priv(p) == NULL ||
      !(priv(p)->s_flags & LEADER_IPC))
	return;
  leader = priv_leader(p);
  /* In shared mode, more than one CPU can deliver at the same time. */
  p->p_reg.IPC_STATUS_REG |=
	IPC_STATUS_SEQ_TO(__sync_add_and_fetch(&leader->p_ipc_seq,
	    call != NOTIFY));
}

/*
 * The receive pool of a service (docs/service-threads.md). A thread of a
 * service that receives with POOLRECV can take the messages that other
 * processes send to the leader of the service. Each CPU has a list of its
 * threads that wait in POOLRECV, of all services, in the order in which they
 * started to wait (pool_waiting): thus a call to a service that finds a thread
 * on its own CPU uses no memory that another CPU changes. A thread stays in
 * the list after it stops to wait (for example for a message to the thread
 * itself): pool_pick() removes such threads when it finds them.
 */

/* Tell if pool thread 't' waits in POOLRECV and can take a message now. */
static int pool_ready(const struct proc *t)
{
  return (t->p_misc_flags & (MF_POOL_RECV | MF_DELIVERMSG)) == MF_POOL_RECV &&
	RTS_ISSET(t, RTS_RECEIVING) && !RTS_ISSET(t, RTS_SENDING) &&
	t->p_getfrom_e == ANY;
}

/*
 * Find the first thread of the pool of 'leader' in the list of 'cpu'. Return
 * the link to it; the link is NULL if the list has no such thread.
 */
static struct proc **pool_find(struct proc *leader, unsigned cpu)
{
  struct proc **pp;

  for (pp = get_cpu_var_ptr(cpu, pool_waiting); *pp != NULL;
      pp = &(*pp)->p_pool_next)
	if (priv_leader(*pp) == leader)
		break;
  return pp;
}

/* Put pool thread 't' at the end of the list of its CPU. */
static void pool_add(struct proc *t)
{
  struct proc **pp;

  t->p_misc_flags |= MF_POOL_RECV;
  if (t->p_misc_flags & MF_POOL_LISTED)
	return;
  for (pp = get_cpu_var_ptr(t->p_cpu, pool_waiting); *pp != NULL;
      pp = &(*pp)->p_pool_next)
	;
  *pp = t;
  t->p_pool_next = NULL;
  t->p_misc_flags |= MF_POOL_LISTED;
}

/* Remove the thread at link 'pp' from its list. */
static void pool_unlink(struct proc **pp)
{
  struct proc *t = *pp;

  *pp = t->p_pool_next;
  t->p_pool_next = NULL;
  t->p_misc_flags &= ~MF_POOL_LISTED;
}

/* Remove pool thread 't' from the list of its CPU, if it is in the list. */
static void pool_remove(struct proc *t)
{
  struct proc **pp;

  if (!(t->p_misc_flags & MF_POOL_LISTED))
	return;
  for (pp = get_cpu_var_ptr(t->p_cpu, pool_waiting); *pp != t;
      pp = &(*pp)->p_pool_next)
	assert(*pp != NULL);
  pool_unlink(pp);
}

/*
 * Give process 'rp', which does not run, to 'cpu'. A pool thread goes to the
 * list of its new CPU.
 */
void pool_move(struct proc *rp, unsigned cpu)
{
  int listed = rp->p_misc_flags & MF_POOL_LISTED;

  pool_remove(rp);
  rp->p_cpu = cpu;
  if (listed)
	pool_add(rp);
}

#ifdef CONFIG_SMP
/*
 * A process on CPU 'cpu' sends a request with SENDREC to pool thread 't',
 * which pool_pick() took from the list of a different CPU. The sender waits,
 * thus its CPU is free: move 't' to it. Then the call uses one CPU, and 't'
 * waits on that CPU for the next call. A service that has a waiting thread
 * for each CPU gets one on each CPU that makes calls. Do not move 't' if its
 * old CPU still uses its context.
 */
static void pool_follow(struct proc *t, unsigned cpu)
{
  if (t->p_cpu == cpu || RTS_ISSET(t, RTS_CPU_STOP) ||
      get_cpu_var(t->p_cpu, proc_ptr) == t ||
      get_cpu_var(t->p_cpu, fpu_owner) == t)
	return;
  assert(!proc_is_runnable(t));
  pool_move(t, cpu);
  t->p_home_cpu = cpu;
}
#endif

/*
 * The process that a message of 'p' comes from: the leader for a thread of
 * a service with LEADER_IPC (VFS), else 'p'. The receivers of the messages
 * of such a service check its endpoint. The alarm of such a thread is also
 * the alarm of the leader (do_setalarm()), because only the leader receives
 * notifications.
 */
struct proc *ipc_proc(struct proc *p)
{
  struct proc *leader;

  if (priv(p) != NULL && (priv(p)->s_flags & LEADER_IPC) &&
      (leader = priv_leader(p)) != p)
	return leader;
  return p;
}

/*
 * The source of the message that 'sender' waits to send: the kernel sends a
 * message for the thread itself (mini_send() with FROM_KERNEL), else the
 * message comes from ipc_proc().
 */
static endpoint_t queued_src(struct proc *sender)
{
  if (sender->p_misc_flags & MF_SENDING_FROM_KERNEL)
	return sender->p_endpoint;
  return ipc_proc(sender)->p_endpoint;
}

/*
 * A LEADER_IPC thread that does a SENDREC waits in the list of its leader:
 * the reply comes to the endpoint of the leader.
 */
static void rwait_add(struct proc *t)
{
  struct proc *leader = priv_leader(t);

  if (t->p_misc_flags & MF_RWAIT_LISTED)
	return;
  t->p_rwait_next = leader->p_reply_waiting;
  leader->p_reply_waiting = t;
  t->p_misc_flags |= MF_RWAIT_LISTED;
}

/* Remove the thread at link 'pp' from the list of its leader. */
static void rwait_unlink(struct proc **pp)
{
  struct proc *t = *pp;

  *pp = t->p_rwait_next;
  t->p_rwait_next = NULL;
  t->p_misc_flags &= ~MF_RWAIT_LISTED;
}

/*
 * Find and remove the thread of 'leader' that waits for a reply from 'src_e',
 * which process 'server' sends. Several threads can wait for a service with a
 * receive pool, and its threads reply in any order: the reply goes to the
 * thread whose request 'server' received. The donation of the request tells
 * this (donate()). The leader itself can also wait for 'src_e': then return
 * NULL if its request went to 'server', or if no thread matches, and the
 * reply goes to the leader. If nothing matches, the reply goes to the thread
 * that is first in the list: a service can receive a request in one thread and
 * reply from another. Remove the threads that do not wait any more.
 */
static struct proc *rwait_pick(struct proc *leader, endpoint_t src_e,
	const struct proc *server)
{
  struct proc **pp, **found = NULL, *t;
  int leader_waits;

  leader_waits = RTS_ISSET(leader, RTS_RECEIVING) &&
	!RTS_ISSET(leader, RTS_SENDING) && leader->p_getfrom_e == src_e;
  if (leader_waits && leader->p_call.d_to == server)
	return NULL;

  pp = &leader->p_reply_waiting;
  while ((t = *pp) != NULL) {
	if (!RTS_ISSET(t, RTS_RECEIVING) || !(t->p_misc_flags & MF_REPLY_PEND)) {
		rwait_unlink(pp);
		continue;
	}
	/* A thread whose request still waits (RTS_SENDING) gets no reply. */
	if (!RTS_ISSET(t, RTS_SENDING) && t->p_getfrom_e == src_e) {
		if (t->p_call.d_to == server) {
			rwait_unlink(pp);
			return t;
		}
		if (found == NULL)
			found = pp;
	}
	pp = &t->p_rwait_next;
  }
  if (found == NULL || leader_waits)
	return NULL;
  t = *found;
  rwait_unlink(found);
  return t;
}

/*
 * The CPU for the thread of a receive pool that takes an asynchronous
 * message: the home CPU of the process of AMF_FOR(), else the CPU of the
 * sender.
 */
static int senda_cpu(const struct proc *sender, unsigned flags)
{
#ifdef CONFIG_SMP
  int slot = AMF_FOR_SLOT(flags);

  if ((flags & AMF_FOR_MASK) && slot >= 0 && slot < NR_PROCS &&
      !isemptyp(proc_addr(slot)))
	return proc_addr(slot)->p_home_cpu;
#endif
  return sender->p_cpu;
}

/*
 * Select a thread of the receive pool of 'leader' for a message that
 * 'sender' sends with the source 'src_e', and remove it from its list.
 * Prefer the thread on CPU 'cpu' (the CPU of the sender, or the home CPU of
 * the process that the request is for); else take a thread of the next CPU
 * that has one. Return NULL if no thread waits, if the sender is a thread of
 * the same service, or if the leader waits for a message from exactly this
 * source (a reply). The source is not always the sender: a thread of a
 * LEADER_IPC service (VFS) sends as its leader.
 */
static struct proc *pool_pick(struct proc *leader, struct proc *sender,
	endpoint_t src_e, int cpu)
{
  struct proc *t, **pp;
  int i;

  if (!(leader->p_misc_flags & MF_POOL_LEADER) ||
      priv_leader(sender) == leader)
	return NULL;
  if (RTS_ISSET(leader, RTS_RECEIVING) && leader->p_getfrom_e == src_e)
	return NULL;

  for (i = 0; i < CONFIG_MAX_CPUS; i++) {
	pp = pool_find(leader, (cpu + i) % CONFIG_MAX_CPUS);
	while ((t = *pp) != NULL) {
		pool_unlink(pp);
		if (pool_ready(t)) {
			t->p_misc_flags &= ~MF_POOL_RECV;
			return t;
		}
		pp = pool_find(leader, (cpu + i) % CONFIG_MAX_CPUS);
	}
  }
  return NULL;
}

/*
 * The POOLRECV call: receive a message for the caller, or else a message
 * for its leader. Block until one comes.
 */
static int mini_pool_receive(struct proc *caller_ptr, message *m_buff_usr)
{
  struct proc *leader = priv_leader(caller_ptr), **xpp, *sender;
  int r, call;

  if (leader == caller_ptr)
	return EPERM;			/* not a thread of a service */
  leader->p_misc_flags |= MF_POOL_LEADER;

  /* The thread is done with the requests that it received. A different thread
   * can have sent the reply, or can send it later: VM lets a request wait for
   * a page of a file, and the thread that receives the page goes on with it.
   */
  drop_requests(caller_ptr);

  /* An unpark came before the call (park.c). */
  if (park_take_unpark(caller_ptr))
	return EINTR;

  /* First the messages for the thread itself. */
  r = mini_receive(caller_ptr, ANY, m_buff_usr, NON_BLOCKING);
  if (r != ENOTREADY)
	return r;

  /* Then the asynchronous messages for the leader. */
  if (has_pending_asend(leader, ANY) != NULL_PRIV_ID &&
      try_async(leader, caller_ptr) == OK) {
	IPC_STATUS_ADD_CALL(caller_ptr, SENDA);
	ipc_seq_add(caller_ptr, ANY, SENDA);
	end_donation(caller_ptr);
	return OK;
  }

  /* Then the processes that wait to send to the leader. */
  xpp = &leader->p_caller_q;
  while ((sender = *xpp) != NULL) {
	if (priv_leader(sender) != leader &&
	    CANRECEIVE(ANY, queued_src(sender), leader, 0,
	    &sender->p_sendmsg)) {
		caller_ptr->p_delivermsg = sender->p_sendmsg;
		caller_ptr->p_delivermsg.m_source = queued_src(sender);
		caller_ptr->p_misc_flags |= MF_DELIVERMSG;
		RTS_UNSET(sender, RTS_SENDING);

		call = (sender->p_misc_flags & MF_REPLY_PEND ? SENDREC : SEND);
		IPC_STATUS_ADD_CALL(caller_ptr, call);
		ipc_seq_add(caller_ptr, ANY, call);
		if (sender->p_misc_flags & MF_SENDING_FROM_KERNEL) {
			IPC_STATUS_ADD_FLAGS(caller_ptr,
			    IPC_FLG_MSG_FROM_KERNEL);
			sender->p_misc_flags &= ~MF_SENDING_FROM_KERNEL;
		}
		if (sender->p_misc_flags & MF_SIG_DELAY)
			sig_delay_done(sender);
		dtk_message(DTK_IPC_RECEIVE, caller_ptr, sender, caller_ptr,
		    caller_ptr->p_delivermsg.m_type, call);

		*xpp = sender->p_q_link;
		sender->p_q_link = NULL;

		/* The client gives its priority to the thread that does the
		 * work, not to the leader.
		 */
		if (is_client(sender)) {
			end_donation(sender);
			donate(sender, caller_ptr);
		}
		end_donation(caller_ptr);
		return OK;
	}
	xpp = &sender->p_q_link;
  }

  /* Nothing: wait for a message for the thread or for the leader. The leader
   * has the donations of the requests that came when no thread waited. The
   * threads have received all of them, thus these donations end, unless the
   * leader itself does a request now.
   */
  if (RTS_ISSET(leader, RTS_RECEIVING) && leader->p_getfrom_e == ANY)
	drop_requests(leader);
  caller_ptr->p_getfrom_e = ANY;
  pool_add(caller_ptr);
  RTS_SET(caller_ptr, RTS_RECEIVING);
  return OK;
}

/*
 * An unpark of thread 'rp' (park.c): if it waits in POOLRECV, end the wait
 * with EINTR and return TRUE.
 */
int pool_unpark(struct proc *rp)
{
  if (!(rp->p_misc_flags & MF_POOL_RECV) || !RTS_ISSET(rp, RTS_RECEIVING) ||
      (rp->p_misc_flags & MF_DELIVERMSG))
	return FALSE;
  pool_clear(rp);
  rp->p_reg.retreg = EINTR;
  RTS_UNSET(rp, RTS_RECEIVING);
  return TRUE;
}

/*
 * The slot 'rp' ends: remove it from the receive pool of its leader. For a
 * leader, remove all threads of its pool from the lists.
 */
void pool_clear(struct proc *rp)
{
  struct proc *leader, **pp, *t;
  unsigned cpu;

  pool_remove(rp);
  if (rp->p_misc_flags & MF_POOL_LEADER)
	for (cpu = 0; cpu < CONFIG_MAX_CPUS; cpu++)
		while (*(pp = pool_find(rp, cpu)) != NULL)
			pool_unlink(pp);
  rp->p_misc_flags &= ~(MF_POOL_RECV | MF_POOL_LEADER);

  if (rp->p_misc_flags & MF_RWAIT_LISTED) {
	leader = priv_leader(rp);
	for (pp = &leader->p_reply_waiting; *pp != NULL;
	    pp = &(*pp)->p_rwait_next) {
		if (*pp == rp) {
			*pp = rp->p_rwait_next;
			break;
		}
	}
  }
  while ((t = rp->p_reply_waiting) != NULL) {
	rp->p_reply_waiting = t->p_rwait_next;
	t->p_rwait_next = NULL;
	t->p_misc_flags &= ~MF_RWAIT_LISTED;
  }
  rp->p_rwait_next = NULL;
  rp->p_misc_flags &= ~MF_RWAIT_LISTED;
}

/*===========================================================================*
 *				mini_notify				     * 
 *===========================================================================*/
int mini_notify(
  const struct proc *caller_ptr,	/* sender of the notification */
  endpoint_t dst_e			/* which process to notify */
)
{
  register struct proc *dst_ptr;
  int src_id;				/* source id for late delivery */
  int dst_p;

  /* A thread of a LEADER_IPC service notifies as its leader. */
  caller_ptr = ipc_proc((struct proc *) caller_ptr);

  if (!isokendpt(dst_e, &dst_p)) {
	util_stacktrace();
	printf("mini_notify: bogus endpoint %d\n", dst_e);
	return EDEADSRCDST;
  }

  dst_ptr = proc_addr(dst_p);
  DTK_PROBE(DTK_IPC_NOTIFY, caller_ptr, caller_ptr->p_endpoint, dst_e, 0, 0, 0);

  /* Check to see if target is blocked waiting for this message. A process 
   * can be both sending and receiving during a SENDREC system call.
   */
  if (WILLRECEIVE(caller_ptr->p_endpoint, dst_ptr, 0, &m_notify_buff) &&
    !(dst_ptr->p_misc_flags & MF_REPLY_PEND)) {
      /* Destination is indeed waiting for a message. Assemble a notification 
       * message and deliver it. Copy from pseudo-source HARDWARE, since the
       * message is in the kernel's address space.
       */ 
      assert(!(dst_ptr->p_misc_flags & MF_DELIVERMSG));

      BuildNotifyMessage(&dst_ptr->p_delivermsg, proc_nr(caller_ptr), dst_ptr);
      dst_ptr->p_delivermsg.m_source = caller_ptr->p_endpoint;
      dst_ptr->p_misc_flags |= MF_DELIVERMSG;

      IPC_STATUS_ADD_CALL(dst_ptr, NOTIFY);
      ipc_seq_add(dst_ptr, dst_ptr->p_getfrom_e, NOTIFY);
      end_donation(dst_ptr);
      RTS_UNSET(dst_ptr, RTS_RECEIVING);

      return(OK);
  } 

  /* Destination is not ready to receive the notification. Add it to the 
   * bit map with pending notifications. Note the indirectness: the privilege id
   * instead of the process number is used in the pending bit map.
   */ 
  src_id = priv(caller_ptr)->s_id;
  set_sys_bit(priv(dst_ptr)->s_notify_pending, src_id); 
  return(OK);
}

#define ASCOMPLAIN(caller, entry, field)	\
	printf("kernel:%s:%d: asyn failed for %s in %s "	\
	"(%d/%zu, tab 0x%lx)\n",__FILE__,__LINE__,	\
field, caller->p_name, entry, priv(caller)->s_asynsize, priv(caller)->s_asyntab)

/* Read an entry of the table of the sender: first its flags, and then the
 * full entry. The sender can run on a different CPU: it writes the message
 * of an entry and then its flags. phys_copy() does not read in order ("rep
 * movsq"), thus one copy of the full entry could get the new flags with the
 * old message. The flags of the first read are the flags of the entry.
 */
#define A_RETR(entry) do {			\
  unsigned a_flags;							\
  if (data_copy(caller_ptr->p_endpoint, table_v + (entry)*sizeof(asynmsg_t) + \
		offsetof(asynmsg_t, flags), KERNEL, (vir_bytes) &a_flags,	\
		sizeof(a_flags)) != OK ||					\
      (__sync_synchronize(), data_copy(caller_ptr->p_endpoint,		\
		table_v + (entry)*sizeof(asynmsg_t), KERNEL,		\
		(vir_bytes) &tabent, sizeof(tabent))) != OK) {		\
	ASCOMPLAIN(caller_ptr, entry, "message entry");			\
	r = EFAULT;							\
	goto asyn_error;						\
  }									\
  tabent.flags = a_flags;						\
  if (tabent.dst == SELF)						\
	tabent.dst = caller_ptr->p_endpoint;				\
} while(0)

/* Write the result of an entry, and then its flags, to the table of the
 * sender. The kernel does not write the other fields: the sender can run on
 * a different CPU, and it can put a new message in the entry when it sees
 * AMF_DONE in the flags.
 */
#define A_INSRT(entry) do {			\
  if (data_copy(KERNEL, (vir_bytes) &tabent.result,			\
		caller_ptr->p_endpoint, table_v + (entry)*sizeof(asynmsg_t) + \
		offsetof(asynmsg_t, result), sizeof(tabent.result)) != OK || \
      (__sync_synchronize(), data_copy(KERNEL, (vir_bytes) &tabent.flags, \
		caller_ptr->p_endpoint, table_v + (entry)*sizeof(asynmsg_t) + \
		offsetof(asynmsg_t, flags), sizeof(tabent.flags))) != OK) {	\
	ASCOMPLAIN(caller_ptr, entry, "message entry");			\
	/* Do NOT set r or goto asyn_error here! */			\
  }									\
} while(0)

/*===========================================================================*
 *				try_deliver_senda			     *
 *===========================================================================*/
int try_deliver_senda(struct proc *caller_ptr,
				asynmsg_t *table,
				size_t size)
{
  int r, dst_p, done, do_notify;
  unsigned int i;
  unsigned flags;
  endpoint_t dst;
  struct proc *dst_ptr, *pool_ptr;
  struct priv *privp;
  asynmsg_t tabent;
  const vir_bytes table_v = (vir_bytes) table;
  message *m_ptr = NULL;

  privp = priv(caller_ptr);

  /* Clear table */
  privp->s_asyntab = -1;
  privp->s_asynsize = 0;
  privp->s_asynendpoint = caller_ptr->p_endpoint;

  if (size == 0) return(OK);  /* Nothing to do, just return */

  /* Scan the table */
  do_notify = FALSE;
  done = TRUE;

  /* Limit size to something reasonable. An arbitrary choice is 16
   * times the number of process table entries.
   *
   * (this check has been duplicated in sys_call but is left here
   * as a sanity check)
   */
  if (size > 16*(NR_TASKS + NR_PROCS)) {
    r = EDOM;
    return r;
  }

  for (i = 0; i < size; i++) {
	/* Process each entry in the table and store the result in the table.
	 * If we're done handling a message, copy the result to the sender. */

	dst = NONE;
	/* Copy message to kernel */
	A_RETR(i);
	flags = tabent.flags;
	dst = tabent.dst;

	if (flags == 0) continue; /* Skip empty entries */

	/* 'flags' field must contain only valid bits */
	if(flags & ~(AMF_VALID|AMF_DONE|AMF_NOTIFY|AMF_NOREPLY|AMF_NOTIFY_ERR|
	    AMF_REQUEST|AMF_FOR_MASK)) {
		r = EINVAL;
		goto asyn_error;
	}
	if (!(flags & AMF_VALID)) { /* Must contain message */
		r = EINVAL;
		goto asyn_error;
	}
	if (flags & AMF_DONE) continue;	/* Already done processing */

	r = OK;
	if (!isokendpt(tabent.dst, &dst_p)) 
		r = EDEADSRCDST; /* Bad destination, report the error */
	else if (iskerneln(dst_p)) 
		r = ECALLDENIED; /* Asyn sends to the kernel are not allowed */
	else if (!may_asynsend_to(caller_ptr, dst_p))
		r = ECALLDENIED; /* Send denied by IPC mask */
	else 	/* r == OK */
		dst_ptr = proc_addr(dst_p);

	/* XXX: RTS_NO_ENDPOINT should be removed */
	if (r == OK && RTS_ISSET(dst_ptr, RTS_NO_ENDPOINT)) {
		r = EDEADSRCDST;
	}

	/* A thread of 'dst' that waits for a reply from the caller takes a
	 * reply; else a thread of the receive pool of 'dst' that waits takes
	 * the message.
	 */
	if (r == OK && ((!(flags & AMF_NOREPLY) &&
	    (pool_ptr = rwait_pick(dst_ptr, caller_ptr->p_endpoint,
	    caller_ptr)) != NULL) ||
	    (pool_ptr = pool_pick(dst_ptr, caller_ptr, caller_ptr->p_endpoint,
	    senda_cpu(caller_ptr, flags))) != NULL))
		dst_ptr = pool_ptr;

	/* Check if 'dst' is blocked waiting for this message.
	 * If AMF_NOREPLY is set, do not satisfy the receiving part of
	 * a SENDREC.
	 */
	if (r == OK && WILLRECEIVE(caller_ptr->p_endpoint, dst_ptr,
	    (vir_bytes)&table[i].msg, NULL) &&
	    (!(flags&AMF_NOREPLY) || !(dst_ptr->p_misc_flags&MF_REPLY_PEND))) {
		/* Destination is indeed waiting for this message. */
		dst_ptr->p_delivermsg = tabent.msg;
		dst_ptr->p_delivermsg.m_source = caller_ptr->p_endpoint;
		dst_ptr->p_misc_flags |= MF_DELIVERMSG;
		IPC_STATUS_ADD_CALL(dst_ptr, SENDA);
		ipc_seq_add(dst_ptr, dst_ptr->p_getfrom_e, SENDA);
		dst_ptr->p_misc_flags &= ~MF_REPLY_PEND;
		end_donation(dst_ptr);
		end_requests(caller_ptr, dst_ptr);
		if (flags & AMF_REQUEST)
			donate_request(caller_ptr, dst_ptr);
		RTS_UNSET(dst_ptr, RTS_RECEIVING);
#if DEBUG_IPC_HOOK
		hook_ipc_msgrecv(&dst_ptr->p_delivermsg, caller_ptr, dst_ptr);
#endif
		dtk_message(DTK_IPC_SEND, caller_ptr, caller_ptr, dst_ptr,
		    dst_ptr->p_delivermsg.m_type, SENDA);
		dtk_message(DTK_IPC_RECEIVE, dst_ptr, caller_ptr, dst_ptr,
		    dst_ptr->p_delivermsg.m_type, SENDA);
	} else if (r == OK) {
		/* Inform receiver that something is pending */
		set_sys_bit(priv(dst_ptr)->s_asyn_pending, 
			    priv(caller_ptr)->s_id); 
		if (flags & AMF_REQUEST)
			donate_request(caller_ptr, dst_ptr);
		done = FALSE;
		continue;
	} 

	/* Store results */
	tabent.result = r;
	tabent.flags = flags | AMF_DONE;
	if (flags & AMF_NOTIFY)
		do_notify = TRUE;
	else if (r != OK && (flags & AMF_NOTIFY_ERR))
		do_notify = TRUE;
	A_INSRT(i);	/* Copy results to caller; ignore errors */
	continue;

asyn_error:
	if (dst != NONE)
		printf("KERNEL senda error %d to %d\n", r, dst);
	else
		printf("KERNEL senda error %d\n", r);
  }

  if (do_notify) 
	mini_notify(proc_addr(ASYNCM), caller_ptr->p_endpoint);

  if (!done) {
	privp->s_asyntab = (vir_bytes) table;
	privp->s_asynsize = size;
  }

  return(OK);
}

/*===========================================================================*
 *				mini_senda				     *
 *===========================================================================*/
static int mini_senda(struct proc *caller_ptr, asynmsg_t *table, size_t size)
{
  struct priv *privp;

  /* A thread of a LEADER_IPC service sends as its leader: the table of the
   * process belongs to the leader.
   */
  caller_ptr = ipc_proc(caller_ptr);
  privp = priv(caller_ptr);
  if (!(privp->s_flags & SYS_PROC)) {
	printf( "mini_senda: warning caller has no privilege structure\n");
	return(EPERM);
  }

  return try_deliver_senda(caller_ptr, table, size);
}


/*===========================================================================*
 *				try_async				     * 
 *===========================================================================*/
static int try_async(struct proc *dst_ptr, struct proc *into_ptr)
{
/* Give a pending asynchronous message to 'dst_ptr' to 'into_ptr': the
 * destination itself or a thread of its receive pool.
 */
  int r;
  struct priv *privp;
  struct proc *src_ptr;
  sys_map_t *map;

  map = &priv(dst_ptr)->s_asyn_pending;

  /* Try all privilege structures */
  for (privp = BEG_PRIV_ADDR; privp < priv_top; ++privp)  {
	if (privp->s_proc_nr == NONE)
		continue;

	if (!get_sys_bit(*map, privp->s_id)) 
		continue;

	src_ptr = proc_addr(privp->s_proc_nr);

#ifdef CONFIG_SMP
	/*
	 * Do not copy from a process which does not have a stable address space
	 * due to VM fiddling with it
	 */
	if (RTS_ISSET(src_ptr, RTS_VMINHIBIT)) {
		src_ptr->p_misc_flags |= MF_SENDA_VM_MISS;
		continue;
	}
#endif

	assert(!(into_ptr->p_misc_flags & MF_DELIVERMSG));
	if ((r = try_one(ANY, src_ptr, dst_ptr, into_ptr)) == OK)
		return(r);
  }

  return(ESRCH);
}


/*===========================================================================*
 *				try_one					     *
 *===========================================================================*/
static int try_one(endpoint_t receive_e, struct proc *src_ptr,
    struct proc *dst_ptr, struct proc *into_ptr)
{
/* Try to receive an asynchronous message from 'src_ptr' to 'dst_ptr'. Give
 * it to 'into_ptr': 'dst_ptr' itself, or a thread of the receive pool of
 * 'dst_ptr'.
 */
  int r = EAGAIN, done, do_notify;
  unsigned int flags, i;
  size_t size;
  endpoint_t dst, src_e;
  struct proc *caller_ptr;
  struct priv *privp;
  asynmsg_t tabent;
  vir_bytes table_v;

  privp = priv(src_ptr);
  if (!(privp->s_flags & SYS_PROC)) return(EPERM);
  size = privp->s_asynsize;
  table_v = privp->s_asyntab;

  /* Clear table pending message flag. We're done unless we're not. */
  unset_sys_bit(priv(dst_ptr)->s_asyn_pending, privp->s_id);

  if (size == 0) return(EAGAIN);
  if (privp->s_asynendpoint != src_ptr->p_endpoint) return EAGAIN;
  if (!may_asynsend_to(src_ptr, proc_nr(dst_ptr))) return (ECALLDENIED);

  caller_ptr = src_ptr;	/* Needed for A_ macros later on */
  src_e = src_ptr->p_endpoint;

  /* Scan the table */
  do_notify = FALSE;
  done = TRUE;

  for (i = 0; i < size; i++) {
  	/* Process each entry in the table and store the result in the table.
  	 * If we're done handling a message, copy the result to the sender.
  	 * Some checks done in mini_senda are duplicated here, as the sender
  	 * could've altered the contents of the table in the meantime.
  	 */

	/* Copy message to kernel */
	A_RETR(i);
	flags = tabent.flags;
	dst = tabent.dst;

	if (flags == 0) continue;	/* Skip empty entries */

	/* 'flags' field must contain only valid bits */
	if(flags & ~(AMF_VALID|AMF_DONE|AMF_NOTIFY|AMF_NOREPLY|AMF_NOTIFY_ERR|
	    AMF_REQUEST|AMF_FOR_MASK))
		r = EINVAL;
	else if (!(flags & AMF_VALID)) /* Must contain message */
		r = EINVAL; 
	else if (flags & AMF_DONE) continue; /* Already done processing */

	/* Clear done flag. The sender is done sending when all messages in the
	 * table are marked done or empty. However, we will know that only
	 * the next time we enter this function or when the sender decides to
	 * send additional asynchronous messages and manages to deliver them
	 * all.
	 */
	done = FALSE;

	if (r == EINVAL)
		goto store_result;

	/* Message must be directed at receiving end */
	if (dst != dst_ptr->p_endpoint) continue;

	if (!CANRECEIVE(receive_e, src_e, dst_ptr,
		table_v + i*sizeof(asynmsg_t) + offsetof(struct asynmsg,msg),
		NULL)) {
		continue;
	}

	/* If AMF_NOREPLY is set, then this message is not a reply to a
	 * SENDREC and thus should not satisfy the receiving part of the
	 * SENDREC. This message is to be delivered later.
	 */
	if ((flags & AMF_NOREPLY) && (into_ptr->p_misc_flags & MF_REPLY_PEND))
		continue;

	/* Destination is ready to receive the message; deliver it */
	r = OK;
	into_ptr->p_delivermsg = tabent.msg;
	into_ptr->p_delivermsg.m_source = src_ptr->p_endpoint;
	into_ptr->p_misc_flags |= MF_DELIVERMSG;
	end_requests(src_ptr, into_ptr);
	if (flags & AMF_REQUEST)
		donate_request(src_ptr, into_ptr);
#if DEBUG_IPC_HOOK
	hook_ipc_msgrecv(&into_ptr->p_delivermsg, src_ptr, into_ptr);
#endif
	dtk_message(DTK_IPC_RECEIVE, into_ptr, src_ptr, into_ptr,
	    into_ptr->p_delivermsg.m_type, SENDA);

store_result:
	/* Store results for sender. We may just have started delivering a
	 * message, so we must not return an error to the caller in the case
	 * that storing the results triggers an error!
	 */
	tabent.result = r;
	tabent.flags = flags | AMF_DONE;
	if (flags & AMF_NOTIFY) do_notify = TRUE;
	else if (r != OK && (flags & AMF_NOTIFY_ERR)) do_notify = TRUE;
	A_INSRT(i);	/* Copy results to sender; ignore errors */

	break;
  }

  if (do_notify) 
	mini_notify(proc_addr(ASYNCM), src_ptr->p_endpoint);

  if (done) {
	privp->s_asyntab = -1;
	privp->s_asynsize = 0;
  } else {
	set_sys_bit(priv(dst_ptr)->s_asyn_pending, privp->s_id);
  }

asyn_error:
  return(r);
}

/*===========================================================================*
 *				cancel_async				     *
 *===========================================================================*/
int cancel_async(struct proc *src_ptr, struct proc *dst_ptr)
{
/* Cancel asynchronous messages from src to dst, because dst is not interested
 * in them (e.g., dst has been restarted) */
  int done, do_notify;
  unsigned int flags, i;
  size_t size;
  endpoint_t dst;
  struct proc *caller_ptr;
  struct priv *privp;
  asynmsg_t tabent;
  vir_bytes table_v;

  privp = priv(src_ptr);
  if (!(privp->s_flags & SYS_PROC)) return(EPERM);
  size = privp->s_asynsize;
  table_v = privp->s_asyntab;

  /* Clear table pending message flag. We're done unless we're not. */
  privp->s_asyntab = -1;
  privp->s_asynsize = 0;
  unset_sys_bit(priv(dst_ptr)->s_asyn_pending, privp->s_id);

  if (size == 0) return(EAGAIN);
  if (!may_send_to(src_ptr, proc_nr(dst_ptr))) return(ECALLDENIED);

  caller_ptr = src_ptr;	/* Needed for A_ macros later on */

  /* Scan the table */
  do_notify = FALSE;
  done = TRUE;


  for (i = 0; i < size; i++) {
  	/* Process each entry in the table and store the result in the table.
  	 * If we're done handling a message, copy the result to the sender.
  	 * Some checks done in mini_senda are duplicated here, as the sender
  	 * could've altered the contents of the table in the mean time.
  	 */

  	int r = EDEADSRCDST;	/* Cancel delivery due to dead dst */

	/* Copy message to kernel */
	A_RETR(i);
	flags = tabent.flags;
	dst = tabent.dst;

	if (flags == 0) continue;	/* Skip empty entries */

	/* 'flags' field must contain only valid bits */
	if(flags & ~(AMF_VALID|AMF_DONE|AMF_NOTIFY|AMF_NOREPLY|AMF_NOTIFY_ERR|
	    AMF_REQUEST|AMF_FOR_MASK))
		r = EINVAL;
	else if (!(flags & AMF_VALID)) /* Must contain message */
		r = EINVAL; 
	else if (flags & AMF_DONE) continue; /* Already done processing */

	/* Message must be directed at receiving end */
	if (dst != dst_ptr->p_endpoint) {
		done = FALSE;
		continue;
	}

	/* Store results for sender */
	tabent.result = r;
	tabent.flags = flags | AMF_DONE;
	if (flags & AMF_NOTIFY) do_notify = TRUE;
	else if (r != OK && (flags & AMF_NOTIFY_ERR)) do_notify = TRUE;
	A_INSRT(i);	/* Copy results to sender; ignore errors */
  }

  if (do_notify) 
	mini_notify(proc_addr(ASYNCM), src_ptr->p_endpoint);

  if (!done) {
	privp->s_asyntab = table_v;
	privp->s_asynsize = size;
  }

asyn_error:
  return(OK);
}

/*===========================================================================*
 *				set_priority				     *
 *===========================================================================*/
static void set_priority(struct proc *rp, int priority)
{
/* Change the priority that pick_proc() uses. A runnable process moves to the
 * queue of the new priority.
 */
  if (rp->p_priority == priority)
	return;
  if (proc_is_runnable(rp)) {
	RTS_SET(rp, RTS_NO_QUANTUM);	/* calls dequeue() */
	rp->p_priority = priority;
	RTS_UNSET(rp, RTS_NO_QUANTUM);	/* calls enqueue() */
  } else
	rp->p_priority = priority;
}

/*===========================================================================*
 *				update_priority				     *
 *===========================================================================*/
static void update_priority(struct proc *rp)
{
/* Give the process the highest of its base priority and of the priorities
 * of its callers. A lower number is a higher priority. The threads of a
 * LEADER_IPC service share the donations (group_donations()).
 */
  struct proc *counter = ipc_proc(rp);
  int q;

  for (q = 0; q < rp->p_base_priority; q++)
	if (counter->p_donors[q] != 0)
		break;
  set_priority(rp, q);
}

/* Tell if 'rp' is a LEADER_IPC service or one of its threads. */
static int is_group(const struct proc *rp)
{
  return priv(rp) != NULL && (priv(rp)->s_flags & LEADER_IPC);
}

/*===========================================================================*
 *				best_donation				     *
 *===========================================================================*/
static struct donation *best_donation(struct proc *rp)
{
/* Find the donation of the highest priority to 'rp', or NULL. A thread of
 * a LEADER_IPC service without a donation of its own (for example the
 * leader, which sends the requests of the threads) works for the clients of
 * the service: then look at the donations to all its threads
 * (group_donations()). A thread with a donation of its own works for that
 * client, and the scan of all threads costs too much for each context
 * switch. The function runs at each context switch (charged_proc()): it
 * scans the threads only when the service has donations (p_group_gifts).
 */
  struct proc *leader = ipc_proc(rp), *tp;
  struct donation *d, *best = NULL;
  struct priv *pp;

  for (d = rp->p_donations; d != NULL; d = d->d_next)
	if (best == NULL || d->d_prio < best->d_prio)
		best = d;
  if (best != NULL || !is_group(rp) ||
      __atomic_load_n(&leader->p_group_gifts, __ATOMIC_RELAXED) == 0)
	return best;
  for (pp = BEG_PRIV_ADDR; pp < priv_top; pp++) {
	if (pp->s_proc_nr == NONE)
		continue;
	tp = proc_addr(pp->s_proc_nr);
	if (tp == rp || (tp != leader && priv_leader(tp) != leader))
		continue;
	for (d = tp->p_donations; d != NULL; d = d->d_next)
		if (best == NULL || d->d_prio < best->d_prio)
			best = d;
  }
  return best;
}

/*===========================================================================*
 *				group_donations				     *
 *===========================================================================*/
static void group_donations(struct proc *leader, int prio)
{
/* The number of donations with priority 'prio' to the threads of LEADER_IPC
 * service 'leader' changed. For the callers, the leader and its threads are
 * one server: a thread that gets a request can wait for a lock that another
 * thread holds (VFS), and that thread must run with the priority of the
 * caller. Thus each thread gets the highest priority of all donations to
 * the service. The leader counts these donations (p_donors). The threads
 * have the base priority of the leader (do_schedctl()), thus a donation
 * with a lower priority changes nothing.
 */
  struct priv *pp;
  struct proc *rp;

  if (prio >= leader->p_base_priority)
	return;
  for (pp = BEG_PRIV_ADDR; pp < priv_top; pp++) {
	if (pp->s_proc_nr == NONE)
		continue;
	rp = proc_addr(pp->s_proc_nr);
	if (rp != leader && priv_leader(rp) != leader)
		continue;
	if (leader->p_donors[prio] != 0) {
		if (prio < rp->p_priority)
			set_priority(rp, prio);
	} else if (prio == rp->p_priority)
		update_priority(rp);
  }
}

/*===========================================================================*
 *				count_donations_to			     *
 *===========================================================================*/
static void count_donations_to(struct proc *counter, struct proc *to)
{
/* Count the donations to 'to' in 'counter' that can raise its priority. The
 * other donations change no priority. They are the common case (a user process
 * calls a service), and they do not use the memory of 'counter', which other
 * CPUs use at the same time.
 */
  struct donation *d;

  for (d = to->p_donations; d != NULL; d = d->d_next) {
	d->d_counted = d->d_prio < counter->p_base_priority;
	if (d->d_counted)
		counter->p_donors[(int) d->d_prio]++;
  }
}

/*===========================================================================*
 *				count_donations				     *
 *===========================================================================*/
static void count_donations(struct proc *counter)
{
/* The base priority of 'counter' changed: count again the donations to it and,
 * for the leader of a LEADER_IPC service, to its threads.
 */
  struct priv *pp;
  struct proc *rp;

  if (ipc_proc(counter) != counter)
	return;			/* the leader counts the donations */
  memset(counter->p_donors, 0, sizeof(counter->p_donors));
  count_donations_to(counter, counter);
  if (!is_group(counter))
	return;
  for (pp = BEG_PRIV_ADDR; pp < priv_top; pp++) {
	if (pp->s_proc_nr == NONE)
		continue;
	rp = proc_addr(pp->s_proc_nr);
	if (rp != counter && priv_leader(rp) == counter)
		count_donations_to(counter, rp);
  }
}

/*===========================================================================*
 *				set_base_priority			     *
 *===========================================================================*/
void set_base_priority(struct proc *rp, int priority)
{
/* SCHED or the boot code sets the priority of a process. */
  rp->p_base_priority = priority;
  count_donations(rp);
  update_priority(rp);
}

/*===========================================================================*
 *				add_donation				     *
 *===========================================================================*/
static void add_donation(struct donation *d, struct proc *from,
	struct proc *to, int request)
{
/* The process 'from' gives its priority to the process 'to'. */
  struct proc *counter = ipc_proc(to);

  d->d_from = from;
  d->d_to = to;
  d->d_prio = from->p_priority;
  d->d_request = request;
  d->d_next = to->p_donations;
  to->p_donations = d;
  d->d_group = is_group(to);
  if (d->d_group)
	__atomic_add_fetch(&counter->p_group_gifts, 1, __ATOMIC_RELAXED);
  d->d_counted = d->d_prio < counter->p_base_priority;
  if (!d->d_counted)
	return;
  if (counter->p_donors[(int) d->d_prio]++ != 0)
	return;
  if (is_group(to))
	group_donations(counter, d->d_prio);
  else if (d->d_prio < to->p_priority)
	set_priority(to, d->d_prio);
}

/*===========================================================================*
 *				remove_donation				     *
 *===========================================================================*/
static void remove_donation(struct donation *d)
{
/* End the donation: the receiver loses the priority of the donation. */
  struct proc *to = d->d_to, *counter = ipc_proc(to);
  struct donation **dp;

  for (dp = &to->p_donations; *dp != d; dp = &(*dp)->d_next)
	assert(*dp != NULL);
  *dp = d->d_next;
  d->d_to = NULL;
  if (d->d_group)
	__atomic_sub_fetch(&counter->p_group_gifts, 1, __ATOMIC_RELAXED);
  /* This kernel entry does the end of the call of the client. */
  if (!d->d_request)
	get_cpulocal_var(kbill_payer) = d->d_from;
  if (!d->d_counted)
	return;
  if (--counter->p_donors[(int) d->d_prio] != 0)
	return;
  if (is_group(to))
	group_donations(counter, d->d_prio);
  else if (d->d_prio == to->p_priority)
	update_priority(to);
}

/*===========================================================================*
 *				is_client				     *
 *===========================================================================*/
static int is_client(const struct proc *rp)
{
/* Tell if the message of 'rp' asks a server for work for which 'rp' waits: a
 * SENDREC, or a page fault, which the kernel sends to VM.
 */
  return (rp->p_misc_flags & MF_REPLY_PEND) || RTS_ISSET(rp, RTS_PAGEFAULT);
}

/*===========================================================================*
 *				donate					     *
 *===========================================================================*/
static void donate(struct proc *caller, struct proc *server)
{
/* The caller starts a SENDREC to the server, or VM handles its page fault: the
 * server runs with the priority of the caller until the reply or the end of the
 * page fault comes (end_donation()). A kernel task does not need a priority.
 */
  if (caller->p_call.d_to != NULL || iskernelp(server) || caller == server)
	return;
  add_donation(&caller->p_call, caller, server, FALSE);
}

/*===========================================================================*
 *				end_donation				     *
 *===========================================================================*/
void end_donation(struct proc *caller)
{
/* The SENDREC of the caller ends: the reply came, or the caller or the
 * server stops. The server loses the priority of the caller.
 */
  if (caller->p_call.d_to != NULL)
	remove_donation(&caller->p_call);
}

/* The donations of the asynchronous requests. A process can have requests
 * to more than one process at a time, thus these donations come from a
 * pool. There is at most one donation for each sender and receiver. When
 * the pool is empty, a request gives no priority.
 */
#define NR_REQUEST_DONATIONS	(2 * (NR_TASKS + NR_PROCS))
static struct donation request_donations[NR_REQUEST_DONATIONS];
static struct donation *free_request_donations;

/*===========================================================================*
 *				donate_request				     *
 *===========================================================================*/
static void donate_request(struct proc *sender, struct proc *receiver)
{
/* The sender sends an asynchronous request (AMF_REQUEST): the receiver runs
 * with the priority of the sender until it sends a message to the sender
 * (end_requests()). The donation starts also if the message cannot be
 * delivered yet: then the receiver gets the CPU to receive it.
 */
  static int initialized;
  struct donation *d;
  int i;

  if (iskernelp(receiver) || sender == receiver)
	return;
  if (sender->p_requests != 0) {
	for (d = receiver->p_donations; d != NULL; d = d->d_next)
		if (d->d_request && d->d_from == sender)
			break;
	if (d != NULL && d->d_prio <= sender->p_priority)
		return;
	if (d != NULL)
		end_request(d);
  }
  if (!initialized) {
	for (i = 0; i < NR_REQUEST_DONATIONS; i++) {
		request_donations[i].d_to = NULL;
		request_donations[i].d_next = free_request_donations;
		free_request_donations = &request_donations[i];
	}
	initialized = TRUE;
  }
  if ((d = free_request_donations) == NULL)
	return;
  free_request_donations = d->d_next;
  add_donation(d, sender, receiver, TRUE);
  sender->p_requests++;
}

/*===========================================================================*
 *				end_request				     *
 *===========================================================================*/
static void end_request(struct donation *d)
{
  d->d_from->p_requests--;
  remove_donation(d);
  d->d_next = free_request_donations;
  free_request_donations = d;
}

/*===========================================================================*
 *				end_requests				     *
 *===========================================================================*/
static void end_requests(struct proc *server, struct proc *client)
{
/* The server sends a message to the client: the requests of the client to
 * the server end. A reply ends all of them: a request without a reply then
 * cannot keep the priority.
 */
  struct donation *d, *next;

  if (client->p_requests == 0)
	return;
  for (d = server->p_donations; d != NULL; d = next) {
	next = d->d_next;
	if (d->d_request && d->d_from == client)
		end_request(d);
  }
}

/*===========================================================================*
 *				has_requests				     *
 *===========================================================================*/
static int has_requests(const struct proc *rp)
{
/* Tell if 'rp' has a donation of an asynchronous request. */
  const struct donation *d;

  for (d = rp->p_donations; d != NULL; d = d->d_next)
	if (d->d_request)
		return TRUE;
  return FALSE;
}

/*===========================================================================*
 *				drop_requests				     *
 *===========================================================================*/
static void drop_requests(struct proc *rp)
{
/* The leader or a thread of a receive pool waits for new work: it does not
 * work on the requests that it received. End their donations.
 */
  struct donation *d, *next;

  for (d = rp->p_donations; d != NULL; d = next) {
	next = d->d_next;
	if (d->d_request)
		end_request(d);
  }
}

/*===========================================================================*
 *				end_all_donations			     *
 *===========================================================================*/
void end_all_donations(struct proc *rp)
{
/* The process stops or its slot changes: end all donations of the process
 * and to the process.
 */
  struct proc *xp;
  struct donation *d;

  end_donation(rp);
  if (rp->p_requests != 0)
	FOR_EACH_PROC_FROM(xp, BEG_PROC_ADDR)
		end_requests(xp, rp);
  while ((d = rp->p_donations) != NULL) {
	if (d->d_request)
		end_request(d);
	else
		remove_donation(d);
  }
}

/*===========================================================================*
 *				charged_proc				     *
 *===========================================================================*/
struct proc *charged_proc(struct proc *rp)
{
/* Find the process that pays for the CPU time of a process. A process with
 * donations does the work of a process that waits for it: the time counts
 * against the quantum of the donor of the highest priority. This is also
 * the case when the donor has a lower priority than the process: else a
 * client of low priority uses the CPU time of servers without limit. If
 * the donor also has donations, its donor pays, and so on.
 */
  struct donation *d;
  int depth;

  for (depth = 0; depth < NR_SCHED_QUEUES; depth++) {
	if ((d = best_donation(rp)) == NULL)
		break;
	rp = d->d_from;
  }
  return rp;
}

/*===========================================================================*
 *				enqueue					     * 
 *===========================================================================*/
void enqueue(
  register struct proc *rp	/* this process is now runnable */
)
{
/* Add 'rp' to one of the queues of runnable processes.  This function is 
 * responsible for inserting a process into one of the scheduling queues. 
 * The mechanism is implemented here.   The actual scheduling policy is
 * defined in sched() and pick_proc().
 *
 * This function can be used x-cpu as it always uses the queues of the cpu the
 * process is assigned to.
 */
  int q;					/* scheduling queue to use */
  struct proc **rdy_head, **rdy_tail;

  assert(proc_is_runnable(rp));

#ifdef CONFIG_SMP
  /* In shared mode, other CPUs change their run queues at the same time. */
  assert(!bkl_is_shared() || rp->p_cpu == cpuid);
  if (rp->p_cpu != rp->p_home_cpu)
	  return_home(rp);
  if (!bkl_is_shared())
	  push_ready(rp);
#endif
  q = rp->p_priority;
  assert(q >= 0);

  KTR(KTRC_SCHED, KTR_EV_ENQUEUE, rp->p_endpoint, rp->p_cpu, q, 0);

  rdy_head = get_cpu_var(rp->p_cpu, run_q_head);
  rdy_tail = get_cpu_var(rp->p_cpu, run_q_tail);

  /* Now add the process to the queue. */
  if (!rdy_head[q]) {		/* add to empty queue */
      rdy_head[q] = rdy_tail[q] = rp; 		/* create a new queue */
      rp->p_nextready = NULL;		/* mark new end */
  } 
  else {					/* add to tail of queue */
      rdy_tail[q]->p_nextready = rp;		/* chain tail of queue */	
      rdy_tail[q] = rp;				/* set new queue tail */
      rp->p_nextready = NULL;		/* mark new end */
  }

  if (cpuid == rp->p_cpu) {
	  /*
	   * enqueueing a process with a higher priority than the current one,
	   * it gets preempted. The current process must be preemptible. Testing
	   * the priority also makes sure that a process does not preempt itself
	   */
	  struct proc * p;
	  p = get_cpulocal_var(proc_ptr);
	  assert(p);
	  if((p->p_priority > rp->p_priority) &&
			  (priv(p)->s_flags & PREEMPTIBLE))
		  RTS_SET(p, RTS_PREEMPTED); /* calls dequeue() */
  }
#ifdef CONFIG_SMP
  /*
   * If the process is on a different CPU, tell that CPU to schedule when it
   * is idle (its timer is off), or when it runs a preemptible process with a
   * lower priority. Else the process waits until the process on that CPU
   * blocks or uses all of its quantum.
   */
  else {
	  struct proc *p = get_cpu_var(rp->p_cpu, proc_ptr);

	  /*
	   * A CPU that has not finished its boot has no current process. It
	   * takes the process from its run queue when it starts.
	   */
	  if (p != NULL && (get_cpu_var(rp->p_cpu, cpu_is_idle) ||
			  (p->p_priority > rp->p_priority &&
			   (priv(p)->s_flags & PREEMPTIBLE))))
		  smp_schedule(rp->p_cpu);
  }
#endif

  /* Make note of when this process was added to queue */
  read_tsc_64(&(get_cpulocal_var(proc_ptr)->p_accounting.enter_queue));


#if DEBUG_SANITYCHECKS
  assert(runqueues_ok_local());
#endif
}

/*===========================================================================*
 *				enqueue_head				     *
 *===========================================================================*/
/*
 * put a process at the front of its run queue. It comes handy when a process is
 * preempted and removed from run queue to not to have a currently not-runnable
 * process on a run queue. We have to put this process back at the fron to be
 * fair
 */
static void enqueue_head(struct proc *rp)
{
  const int q = rp->p_priority;	 		/* scheduling queue to use */

  struct proc **rdy_head, **rdy_tail;

  assert(proc_ptr_ok(rp));
  assert(proc_is_runnable(rp));

  /*
   * the process was runnable without its quantum expired when dequeued. A
   * process with no time left should have been handled else and differently
   */
  assert(rp->p_cpu_time_left);

  assert(q >= 0);


  rdy_head = get_cpu_var(rp->p_cpu, run_q_head);
  rdy_tail = get_cpu_var(rp->p_cpu, run_q_tail);

  /* Now add the process to the queue. */
  if (!rdy_head[q]) {		/* add to empty queue */
	rdy_head[q] = rdy_tail[q] = rp; 	/* create a new queue */
	rp->p_nextready = NULL;			/* mark new end */
  } else {					/* add to head of queue */
	rp->p_nextready = rdy_head[q];		/* chain head of queue */
	rdy_head[q] = rp;			/* set new queue head */
  }

  /* Make note of when this process was added to queue */
  read_tsc_64(&(get_cpulocal_var(proc_ptr->p_accounting.enter_queue)));


  /* Process accounting for scheduling */
  rp->p_accounting.dequeues--;
  rp->p_accounting.preempted++;

#if DEBUG_SANITYCHECKS
  assert(runqueues_ok_local());
#endif
}

/*===========================================================================*
 *				dequeue					     * 
 *===========================================================================*/
void dequeue(struct proc *rp)
/* this process is no longer runnable */
{
/* A process must be removed from the scheduling queues, for example, because
 * it has blocked.  If the currently active process is removed, a new process
 * is picked to run by calling pick_proc().
 *
 * This function can operate x-cpu as it always removes the process from the
 * queue of the cpu the process is currently assigned to.
 */
  int q = rp->p_priority;		/* queue to use */
  struct proc **xpp;			/* iterate over queue */
  struct proc *prev_xp;
  u64_t tsc, tsc_delta;

  struct proc **rdy_tail;

  assert(proc_ptr_ok(rp));
  assert(!proc_is_runnable(rp));

  KTR(KTRC_SCHED, KTR_EV_DEQUEUE, rp->p_endpoint, rp->p_cpu, rp->p_rts_flags,
	0);

  /* Side-effect for kernel: check if the task's stack still is ok? */
  assert (!iskernelp(rp) || *priv(rp)->s_stack_guard == STACK_GUARD);

  rdy_tail = get_cpu_var(rp->p_cpu, run_q_tail);

  /* Now make sure that the process is not in its ready queue. Remove the 
   * process if it is found. A process can be made unready even if it is not 
   * running by being sent a signal that kills it.
   */
  prev_xp = NULL;				
  for (xpp = get_cpu_var_ptr(rp->p_cpu, run_q_head[q]); *xpp;
		  xpp = &(*xpp)->p_nextready) {
      if (*xpp == rp) {				/* found process to remove */
          *xpp = (*xpp)->p_nextready;		/* replace with next chain */
          if (rp == rdy_tail[q]) {		/* queue tail removed */
              rdy_tail[q] = prev_xp;		/* set new tail */
	  }

          break;
      }
      prev_xp = *xpp;				/* save previous in chain */
  }

	
  /* Process accounting for scheduling */
  rp->p_accounting.dequeues++;

  /* this is not all that accurate on virtual machines, especially with
     IO bound processes that only spend a short amount of time in the queue
     at a time. */
  if (rp->p_accounting.enter_queue) {
	read_tsc_64(&tsc);
	tsc_delta = tsc - rp->p_accounting.enter_queue;
	rp->p_accounting.time_in_queue = rp->p_accounting.time_in_queue +
		tsc_delta;
	rp->p_accounting.enter_queue = 0;
  }

  /* For ps(1), remember when the process was last dequeued. */
  rp->p_dequeued = get_monotonic();

#if DEBUG_SANITYCHECKS
  assert(runqueues_ok_local());
#endif
}

/*===========================================================================*
 *				pick_proc				     * 
 *===========================================================================*/
static struct proc * pick_proc(void)
{
/* Decide who to run now.  A new process is selected and returned.
 * When a billable process is selected, record it in 'bill_ptr', so that the 
 * clock task can tell who to bill for system time.
 *
 * This function always uses the run queues of the local cpu!
 */
  register struct proc *rp;			/* process to run */
  struct proc **rdy_head;
  int q;				/* iterate over queues */

  /* Check each of the scheduling queues for ready processes. The number of
   * queues is defined in proc.h, and priorities are set in the task table.
   * If there are no processes ready to run, return NULL.
   */
  rdy_head = get_cpulocal_var(run_q_head);
  for (q=0; q < NR_SCHED_QUEUES; q++) {	
	if(!(rp = rdy_head[q])) {
		TRACE(VF_PICKPROC, printf("cpu %d queue %d empty\n", cpuid, q););
		continue;
	}
	assert(proc_is_runnable(rp));
#ifdef CONFIG_SMP
	/* A process is only on the run queue of its own CPU. */
	assert(rp->p_cpu == cpuid);
#endif
	if (priv(rp)->s_flags & BILLABLE)	 	
		get_cpulocal_var(bill_ptr) = rp; /* bill for system time */
	return rp;
  }
  return NULL;
}

/*===========================================================================*
 *				endpoint_lookup				     *
 *===========================================================================*/
struct proc *endpoint_lookup(endpoint_t e)
{
	int n;

	if(!isokendpt(e, &n)) return NULL;

	return proc_addr(n);
}

/*===========================================================================*
 *				isokendpt_f				     *
 *===========================================================================*/
#if DEBUG_ENABLE_IPC_WARNINGS
int isokendpt_f(const char * file, int line, endpoint_t e, int * p,
	const int fatalflag)
#else
int isokendpt_f(endpoint_t e, int * p, const int fatalflag)
#endif
{
	int ok = 0;
	/* Convert an endpoint number into a process number.
	 * Return nonzero if the process is alive with the corresponding
	 * generation number, zero otherwise.
	 *
	 * This function is called with file and line number by the
	 * isokendpt_d macro if DEBUG_ENABLE_IPC_WARNINGS is defined,
	 * otherwise without. This allows us to print the where the
	 * conversion was attempted, making the errors verbose without
	 * adding code for that at every call.
	 * 
	 * If fatalflag is nonzero, we must panic if the conversion doesn't
	 * succeed.
	 */
	*p = _ENDPOINT_P(e);
	ok = 0;
	if(isokprocn(*p) && !isemptyn(*p) && proc_addr(*p)->p_endpoint == e)
		ok = 1;
	if(!ok && fatalflag)
		panic("invalid endpoint: %d",  e);
	return ok;
}

static void notify_scheduler(struct proc *p)
{
	message m_no_quantum;
	int err;

	assert(!proc_kernel_scheduler(p));

	/* dequeue the process */
	RTS_SET(p, RTS_NO_QUANTUM);
	/*
	 * Notify the process's scheduler that it has run out of
	 * quantum. This is done by sending a message to the scheduler
	 * on the process's behalf
	 */
	m_no_quantum.m_source = p->p_endpoint;
	m_no_quantum.m_type   = SCHEDULING_NO_QUANTUM;
	m_no_quantum.m_krn_lsys_schedule.acnt_queue = cpu_time_2_ms(p->p_accounting.time_in_queue);
	m_no_quantum.m_krn_lsys_schedule.acnt_deqs      = p->p_accounting.dequeues;
	m_no_quantum.m_krn_lsys_schedule.acnt_ipc_sync  = p->p_accounting.ipc_sync;
	m_no_quantum.m_krn_lsys_schedule.acnt_ipc_async = p->p_accounting.ipc_async;
	m_no_quantum.m_krn_lsys_schedule.acnt_preempt   = p->p_accounting.preempted;
	m_no_quantum.m_krn_lsys_schedule.acnt_cpu       = cpuid;
	m_no_quantum.m_krn_lsys_schedule.acnt_cpu_load  = cpu_load();

	/* Reset accounting */
	reset_proc_accounting(p);

	if ((err = mini_send(p, p->p_scheduler->p_endpoint,
					&m_no_quantum, FROM_KERNEL))) {
		panic("WARNING: Scheduling: mini_send returned %d\n", err);
	}

	/* The process waits for the scheduler as for a server: the scheduler
	 * runs with the priority of the process until sched_proc().
	 */
	donate(p, p->p_scheduler);
}

void proc_no_time(struct proc * p)
{
	if (!proc_kernel_scheduler(p) && priv(p)->s_flags & PREEMPTIBLE) {
		/* this dequeues the process */
		notify_scheduler(p);
	}
	else {
		/*
		 * non-preemptible processes only need their quantum to
		 * be renewed. In fact, they by pass scheduling
		 */
		p->p_cpu_time_left = ms_2_cpu_time(p->p_quantum_size_ms);
#if DEBUG_RACE
		RTS_SET(p, RTS_PREEMPTED);
		RTS_UNSET(p, RTS_PREEMPTED);
#endif
	}
}

void reset_proc_accounting(struct proc *p)
{
  p->p_accounting.preempted = 0;
  p->p_accounting.ipc_sync  = 0;
  p->p_accounting.ipc_async = 0;
  p->p_accounting.dequeues  = 0;
  p->p_accounting.time_in_queue = 0;
  p->p_accounting.enter_queue = 0;
}
	
void copr_not_available_handler(void)
{
	struct proc * p;
	struct proc ** local_fpu_owner;
	/*
	 * Disable the FPU exception (both for the kernel and for the process
	 * once it's scheduled), and initialize or restore the FPU state.
	 */

	disable_fpu_exception();

	p = get_cpulocal_var(proc_ptr);

	/* if FPU is not owned by anyone, do not store anything */
	local_fpu_owner = get_cpulocal_var_ptr(fpu_owner);
	if (*local_fpu_owner != NULL) {
		assert(*local_fpu_owner != p);
		if (!get_cpulocal_var(fpu_saved))
			save_local_fpu(*local_fpu_owner, FALSE /*retain*/);
	}

	/*
	 * restore the current process' state and let it run again, do not
	 * schedule!
	 */
	if (restore_fpu(p) != OK) {
		/* Restoring FPU state failed. This is always the process's own
		 * fault. Send a signal, and schedule another process instead.
		 */
		*local_fpu_owner = NULL;		/* release FPU */
		cause_sig(proc_nr(p), SIGFPE);
		return;
	}

	*local_fpu_owner = p;
	get_cpulocal_var(fpu_saved) = 0;

	/*
	 * The entry called context_stop(), which takes the big kernel lock and
	 * does the requests of other CPUs. A request can have stopped p. Then
	 * return: the entry continues in switch_to_user(), which picks another
	 * process.
	 */
	if (!proc_is_runnable(p))
		return;

	context_stop(proc_addr(KERNEL));
	restore_user_context(p);
	NOT_REACHABLE;
}

void release_fpu(struct proc * p) {
	struct proc ** fpu_owner_ptr;

	fpu_owner_ptr = get_cpu_var_ptr(p->p_cpu, fpu_owner);

	if (*fpu_owner_ptr == p)
		*fpu_owner_ptr = NULL;
}

void ser_dump_proc(void)
{
        struct proc *pp;

        for (pp= BEG_PROC_ADDR; pp < END_PROC_ADDR; pp++)
        {
                if (isemptyp(pp))
                        continue;
                print_proc_recursive(pp);
        }
}
