/* This file contains a simple exception handler.  Exceptions in user
 * processes are converted to signals. Exceptions in a kernel task cause
 * a panic.
 */

#include "kernel/kernel.h"
#include "arch_proto.h"
#include <signal.h>
#include <string.h>
#include <assert.h>
#include <machine/vm.h>

/* The signal of each exception, and its si_code for siginfo_t. If at_pc is
 * set, si_addr is the address of the instruction; otherwise it is 0.
 */
struct ex_s {
	char *msg;
	int signum;
	int minprocessor;
	int code;
	int at_pc;
};

static struct ex_s ex_data[] = {
	{ "Divide error", SIGFPE, 86, FPE_INTDIV, 1 },
	{ "Debug exception", SIGTRAP, 86, TRAP_TRACE, 1 },
	{ "Nonmaskable interrupt", SIGBUS, 86, BUS_OBJERR, 0 },
	{ "Breakpoint", SIGEMT, 86, TRAP_BRKPT, 1 },
	{ "Overflow", SIGFPE, 86, FPE_INTOVF, 1 },
	{ "Bounds check", SIGFPE, 186, FPE_FLTSUB, 1 },
	{ "Invalid opcode", SIGILL, 186, ILL_ILLOPC, 1 },
	{ "Coprocessor not available", SIGFPE, 186, FPE_FLTINV, 1 },
	{ "Double fault", SIGBUS, 286, BUS_OBJERR, 0 },
	{ "Coprocessor segment overrun", SIGSEGV, 286, SI_NOINFO, 0 },
	{ "Invalid TSS", SIGSEGV, 286, SI_NOINFO, 0 },
	{ "Segment not present", SIGSEGV, 286, SI_NOINFO, 0 },
	{ "Stack exception", SIGSEGV, 286, SI_NOINFO, 0 },	/* STACK_FAULT already used */
	{ "General protection", SIGSEGV, 286, SI_NOINFO, 0 },
	{ "Page fault", SIGSEGV, 386, SEGV_MAPERR, 0 },		/* not close */
	{ NULL, SIGILL, 0, ILL_ILLTRP, 1 },			/* probably software trap */
	{ "Coprocessor error", SIGFPE, 386, FPE_FLTINV, 1 },
	{ "Alignment check", SIGBUS, 386, BUS_ADRALN, 0 },
	{ "Machine check", SIGBUS, 386, BUS_OBJERR, 0 },
	{ "SIMD exception", SIGFPE, 386, FPE_FLTINV, 1 },
};

static void inkernel_disaster(struct proc *saved_proc,
	struct exception_frame *frame, struct ex_s *ep, int is_nested);

static void proc_stacktrace_execute(struct proc *whichproc, reg_t v_bp, reg_t pc);

static void pagefault( struct proc *pr,
			struct exception_frame * frame,
			int is_nested)
{
	int in_physcopy = 0, in_memset = 0;

	reg_t pagefaultcr2;
	message m_pagefault;
	int err;

	pagefaultcr2 = read_cr2();

#if 0
	printf("kernel: pagefault in pr %d, addr 0x%lx, his cr3 0x%lx, actual cr3 0x%lx\n",
		pr->p_endpoint, pagefaultcr2, pr->p_seg.p_cr3, read_cr3());
#endif

	in_physcopy = (frame->eip > (vir_bytes) phys_copy) &&
	   (frame->eip < (vir_bytes) phys_copy_fault);

	in_memset = (frame->eip > (vir_bytes) phys_memset) &&
	   (frame->eip < (vir_bytes) memset_fault);

	if((is_nested || iskernelp(pr)) &&
		get_cpulocal_var(catch_pagefaults) &&
		(in_physcopy || in_memset)) {
#if 0
		printf("pf caught! addr 0x%lx\n", pagefaultcr2);
#endif
		if (is_nested) {
			if(in_physcopy) {
				assert(!in_memset);
				frame->eip = (reg_t) phys_copy_fault_in_kernel;
			} else {
				frame->eip = (reg_t) memset_fault_in_kernel;
			}
		}
		else {
			pr->p_reg.pc = (reg_t) phys_copy_fault;
			pr->p_reg.retreg = pagefaultcr2;
		}
	
		return;
	}

	if(is_nested) {
		printf("pagefault in kernel at pc 0x%lx address 0x%lx\n",
			frame->eip, pagefaultcr2);
		inkernel_disaster(pr, frame, NULL, is_nested);
	}

	/* VM can't handle page faults. */
	if(priv_leader(pr)->p_endpoint == VM_PROC_NR) {
		/* Page fault we can't / don't want to
		 * handle.
		 */
		printf("pagefault for VM on CPU %d, "
			"pc = 0x%lx, addr = 0x%lx, flags = 0x%lx, is_nested %d\n",
			cpuid, pr->p_reg.pc, pagefaultcr2, frame->errcode,
			is_nested);
		proc_stacktrace(pr);
		printf("pc of pagefault: 0x%lx\n", frame->eip);
		panic("pagefault in VM");

		return;
	}

	/* tell Vm about the pagefault */
	m_pagefault.m_source = pr->p_endpoint;
	m_pagefault.m_type   = VM_PAGEFAULT;
	m_pagefault.m_krn_vm_pagefault.addr = pagefaultcr2;
	m_pagefault.m_krn_vm_pagefault.flags = frame->errcode;

#ifdef CONFIG_SMP
	if (bkl_is_shared()) {
		if (fast_pagefault(pr, &m_pagefault))
			return;
		bkl_upgrade();
	}
#endif

	/* Don't schedule this process until pagefault is handled. */
	RTS_SET(pr, RTS_PAGEFAULT);

	if ((err = mini_send(pr, VM_PROC_NR,
					&m_pagefault, FROM_KERNEL))) {
		panic("WARNING: pagefault: mini_send returned %d\n", err);
	}

	return;
}

static void inkernel_disaster(struct proc *saved_proc,
	struct exception_frame * frame, struct ex_s *ep,
	int is_nested)
{
#if USE_SYSDEBUG
  if(ep) {
	if (ep->msg == NULL)
		printf("\nIntel-reserved exception %ld\n", frame->vector);
	  else
		printf("\n%s\n", ep->msg);
  }

  printf("cpu %d is_nested = %d ", cpuid, is_nested);

  printf("vec_nr= %ld, trap_errno= 0x%lx, rip= 0x%lx, "
	"cs= 0x%lx, rflags= 0x%lx rsp 0x%lx\n",
	frame->vector, frame->errcode, frame->eip,
	frame->cs, frame->eflags, frame->esp);

  /* The entry code (mpx.S) pushes the registers below the frame: a word of
   * padding, then %rax, %rcx, %rdx, %rbx, %rbp, %rsi and %rdi.
   */
#define REG(n) (((reg_t *)frame)[-(n)])
  if (is_nested) {
	printf("KERNEL registers :\n");
	printf("\t%%rax 0x%016lx %%rbx 0x%016lx %%rcx 0x%016lx\n"
		  "\t%%rdx 0x%016lx %%rbp 0x%016lx %%rsi 0x%016lx\n"
		  "\t%%rdi 0x%016lx\n",
		  REG(2), REG(5), REG(3), REG(4), REG(6), REG(7), REG(8));
  }

  if (is_nested) {
  	reg_t k_ebp = REG(6);
  	printf("KERNEL stacktrace, starting with ebp = 0x%lx:\n", k_ebp);
  	proc_stacktrace_execute(proc_addr(SYSTEM), k_ebp, frame->eip);
  }

  if (saved_proc) {
	  printf("scheduled was: process %d (%s), ", saved_proc->p_endpoint, saved_proc->p_name);
	  printf("pc = 0x%lx\n", saved_proc->p_reg.pc);
	  proc_stacktrace(saved_proc);

	  panic("Unhandled kernel exception");
  }

  /* in an early stage of boot process we don't have processes yet */
  panic("exception in kernel while booting, no saved_proc yet");
#endif /* USE_SYSDEBUG */
}

/*===========================================================================*
 *				exception				     *
 *===========================================================================*/
void exception_handler(int is_nested, struct exception_frame * frame)
{
/* An exception or unexpected interrupt has occurred. */
  register struct ex_s *ep;
  struct proc *saved_proc;

  /* Save proc_ptr, because it may be changed by debug statements. */
  saved_proc = get_cpulocal_var(proc_ptr);
  
  ep = &ex_data[frame->vector];

  if (frame->vector == 2) {		/* spurious NMI on some machines */
	printf("got spurious NMI\n");
	return;
  }

  /*
   * handle special cases for nested problems as they might be tricky or filter
   * them out quickly if the traps are not nested
   */
  if (is_nested) {
	/*
	 * if a problem occured while copying a message from userspace because
	 * of a wrong pointer supplied by userland, handle it the only way we
	 * can handle it ...
	 */
	if (((void*)frame->eip >= (void*)copy_msg_to_user &&
			(void*)frame->eip <= (void*)__copy_msg_to_user_end) ||
			((void*)frame->eip >= (void*)copy_msg_from_user &&
			(void*)frame->eip <= (void*)__copy_msg_from_user_end)) {
		switch(frame->vector) {
		/* these error are expected */
		case PAGE_FAULT_VECTOR:
		case PROTECTION_VECTOR:
			frame->eip = (reg_t) __user_copy_msg_pointer_failure;
			return;
		default:
			panic("Copy involving a user pointer failed unexpectedly!");
		}
	}

	/* Pass any error resulting from restoring FPU state, as a FPU
	 * exception to the process.
	 */
	if ((void*)frame->eip >= (void*)fxrstor &&
			(void *)frame->eip <= (void*)__fxrstor_end) {
		frame->eip = (reg_t) __frstor_failure;
		return;
	}

  	if(frame->vector == DEBUG_VECTOR
		&& (saved_proc->p_reg.psw & TRACEBIT)
		&& (saved_proc->p_seg.p_kern_trap_style == KTS_NONE)) {
		/* Getting a debug trap in the kernel is legitimate
		 * if a traced process entered the kernel using syscall;
		 * the trap flag is not cleared then.
		 *
		 * It triggers on the first kernel entry so the trap
		 * style is still KTS_NONE.
		 */

		frame->eflags &= ~TRACEBIT;

		return;

		/* If control passes, this case is not recognized as legitimate
		 * and we panic later on after all.
		 */
	}
  }

  if(frame->vector == PAGE_FAULT_VECTOR) {
	pagefault(saved_proc, frame, is_nested);
	return;
  }

  /* If an exception occurs while running a process, the is_nested variable
   * will be zero. Exceptions in interrupt handlers or system traps will make
   * is_nested non-zero.
   */
  if (is_nested == 0 && ! iskernelp(saved_proc)) {
	/* The I/O privilege level belongs to the process. A thread that
	 * ran on a different CPU when its process got the level (see
	 * do_iopenable()) does not have it yet: give it the level, and
	 * let it do the port instruction again.
	 */
	if (frame->vector == PROTECTION_VECTOR &&
	    (saved_proc->p_reg.psw & IOPL_MASK) != IOPL_MASK &&
	    priv(priv_leader(saved_proc))->s_iopl) {
		enable_iop(saved_proc);
		return;
	}
	/* Traps (SIGTRAP) are normal when a debugger steps a process. */
	if (config_user_exceptions && ep->signum != SIGTRAP) {
		printf("kernel: %s in %d (%s): errcode 0x%lx, rip 0x%lx, "
		    "rsp 0x%lx\n", ep->msg != NULL ? ep->msg : "exception",
		    saved_proc->p_endpoint,
		    saved_proc->p_name, (unsigned long)frame->errcode,
		    (unsigned long)frame->eip,
		    (unsigned long)saved_proc->p_reg.sp);
		proc_stacktrace(saved_proc);
	}
	cause_fault_sig(proc_nr(saved_proc), ep->signum, ep->code,
	    ep->at_pc ? (vir_bytes)frame->eip : 0);
	return;
  }

  /* Exception in system code. This is not supposed to happen. */
  inkernel_disaster(saved_proc, frame, ep, is_nested);

  panic("return from inkernel_disaster");
}

#if USE_SYSDEBUG
/*===========================================================================*
 *				proc_stacktrace_execute			     *
 *===========================================================================*/
static void proc_stacktrace_execute(struct proc *whichproc, reg_t v_bp, reg_t pc)
{
	reg_t v_hbp;
	int iskernel;
	int n = 0;

	iskernel = iskernelp(whichproc);

	printf("%-8.8s %6d 0x%lx ",
		whichproc->p_name, whichproc->p_endpoint, pc);

	while(v_bp) {
		reg_t v_pc;

#define PRCOPY(pr, pv, v, n) \
  (iskernel ? (memcpy((char *) v, (char *) pv, n), OK) : \
     data_copy(pr->p_endpoint, pv, KERNEL, (vir_bytes) (v), n))

	        if(PRCOPY(whichproc, v_bp, &v_hbp, sizeof(v_hbp)) != OK) {
			printf("(v_bp 0x%lx ?)", v_bp);
			break;
		}
		if(PRCOPY(whichproc, v_bp + sizeof(v_pc), &v_pc, sizeof(v_pc)) != OK) {
			printf("(v_pc 0x%lx ?)", v_bp + sizeof(v_pc));
			break;
		}
		printf("0x%lx ", (unsigned long) v_pc);
		if(v_hbp != 0 && v_hbp <= v_bp) {
			printf("(hbp 0x%lx ?)", v_hbp);
			break;
		}
		v_bp = v_hbp;
		if(n++ > 50) {
			printf("(truncated after %d steps) ", n);
			break;
		}
	}
	printf("\n");
}
#endif /* USE_SYSDEBUG */

/*===========================================================================*
 *				proc_stacktrace			     *
 *===========================================================================*/
void proc_stacktrace(struct proc *whichproc)
{
	if(whichproc->p_seg.p_kern_trap_style == KTS_NONE) {
		printf("WARNING: stacktrace of running process\n");
	}

	/* All kernel entries save the frame pointer of the process. */
#if USE_SYSDEBUG
	proc_stacktrace_execute(whichproc, whichproc->p_reg.fp,
		whichproc->p_reg.pc);
#endif /* USE_SYSDEBUG */
}

void enable_fpu_exception(void)
{
	reg_t cr0 = read_cr0();
	if(!(cr0 & I386_CR0_TS))
		write_cr0(cr0 | I386_CR0_TS);
}

void disable_fpu_exception(void)
{
	clts();
}

