/*
 * The lowest layer of the kernel on x86_64: the entries of interrupts,
 * exceptions, IPC and kernel calls, and the return to user mode.
 *
 * The kernel is entered because of IPC, kernel calls, interrupts or
 * exceptions. The TSS (interrupts and exceptions) and the per-CPU area
 * x86_64_percpu (SYSCALL) give the kernel stack. The entry code saves the
 * context of the user process to the process table and calls the handler.
 * Then switch_to_user() selects the next process and returns to user mode.
 *
 * The top of the kernel stack has the pointer to the current process
 * (see arch_finish_switch_to_user()) and the cpu id.
 *
 * The C code needs a stack that is aligned to 16 bytes at each call. A
 * trap from user mode leaves the stack aligned to 8 bytes: the entry code
 * aligns the stack before it calls C code. The kernel stack of a trap from
 * user mode is not used again after the return to user mode.
 */

#include "kernel/kernel.h" /* configures the kernel */

#include <machine/vm.h>
#include <minix/config.h>
#include <minix/const.h>
#include <minix/ipcconst.h>
#include <minix/com.h>
#include <machine/asm.h>
#include <machine/interrupt.h>
#include "archconst.h"
#include "kernel/const.h"
#include "kernel/proc.h"
#include "sconst.h"
#include <machine/multiboot.h>

#include "arch_proto.h" /* K_STACK_SIZE */

IMPORT(copr_not_available_handler)
IMPORT(context_stop_kcall)
IMPORT(context_stop_exception)
IMPORT(switch_to_user)

	.text

/* Align the stack for a call to C code. */
#define ALIGN_STACK	andq	$-16, %rsp

/*===========================================================================*/
/*				interrupt handlers			     */
/*===========================================================================*/

#define PIC_IRQ_HANDLER(irq)	\
	movl	$irq, %edi						;\
	call	_C_LABEL(irq_handle)	/* intr_handle(irq_handlers[irq]) */

#define EOI_MASTER	\
	movb	$END_OF_INT, %al					;\
	outb	$INT_CTL	/* reenable interrupts in master pic */

#define EOI_SLAVE	\
	EOI_MASTER							;\
	outb	$INT2_CTL	/* reenable slave 8259 */

/*
 * An interrupt from user mode saves the process context and ends in
 * switch_to_user(). An interrupt in the kernel can only come in
 * halt_cpu(): the handler returns to the idle loop.
 */
#define HWINT(irq, eoi)	\
	TEST_INT_IN_KERNEL(0, 0f)					;\
									\
	SAVE_PROCESS_CTX(0, KTS_INT_HARD)				;\
	ALIGN_STACK							;\
	movq	%rbp, %rdi						;\
	xorl	%ebp, %ebp	/* for stack trace */			;\
	call	_C_LABEL(context_stop)					;\
	PIC_IRQ_HANDLER(irq)						;\
	eoi								;\
	jmp	_C_LABEL(switch_to_user)				;\
									\
0:									\
	PUSH_ALL							;\
	movq	%rsp, %rbx						;\
	ALIGN_STACK							;\
	IDLE_INT_ENTRY							\
	PIC_IRQ_HANDLER(irq)						;\
	eoi								;\
	movq	%rbx, %rsp						;\
	IDLE_INT_RETURN_FIXUP						;\
	POP_ALL								;\
	iretq

ENTRY(hwint00)
	HWINT(0, EOI_MASTER)
ENTRY(hwint01)
	HWINT(1, EOI_MASTER)
ENTRY(hwint02)
	HWINT(2, EOI_MASTER)
ENTRY(hwint03)
	HWINT(3, EOI_MASTER)
ENTRY(hwint04)
	HWINT(4, EOI_MASTER)
ENTRY(hwint05)
	HWINT(5, EOI_MASTER)
ENTRY(hwint06)
	HWINT(6, EOI_MASTER)
ENTRY(hwint07)
	HWINT(7, EOI_MASTER)
ENTRY(hwint08)
	HWINT(8, EOI_SLAVE)
ENTRY(hwint09)
	HWINT(9, EOI_SLAVE)
ENTRY(hwint10)
	HWINT(10, EOI_SLAVE)
ENTRY(hwint11)
	HWINT(11, EOI_SLAVE)
ENTRY(hwint12)
	HWINT(12, EOI_SLAVE)
ENTRY(hwint13)
	HWINT(13, EOI_SLAVE)
ENTRY(hwint14)
	HWINT(14, EOI_SLAVE)
ENTRY(hwint15)
	HWINT(15, EOI_SLAVE)

/*===========================================================================*/
/*				SYSCALL entry				     */
/*===========================================================================*/
/*
 * SYSCALL saves the user %rip in %rcx and the user RFLAGS in %r11, and
 * clears the RFLAGS bits of FMASK (IF, TF, DF, AC). It does not change
 * %rsp. The entry gets the kernel stack from the per-CPU area with %gs
 * between two swapgs instructions: interrupts are off in this window, and
 * the rest of the kernel does not use %gs. The entry changes no user
 * register before it saves it, so all registers can carry arguments.
 * The user stub (usermapped_glo_ipc.S) gives:
 *   %edi	IPCVEC_UM or KERVEC_UM
 *   %rax	IPC: the endpoint (or the SENDA count); kernel call: the message
 *   %rbx	IPC: the message (or the SENDA table)
 *   %esi	IPC: the call (SEND, RECEIVE, ...)
 * The kernel restores %rsp, %rip, RFLAGS, %rax (the result) and %rbx (the
 * status); the user stub saves the other registers that it needs.
 *
 * A process with a FreeBSD shim (p_shim, docs/freebsd-compat.md) makes
 * MINIX calls only from the shim. A SYSCALL from a different address is a
 * FreeBSD system call: the entry continues the process at the shim entry,
 * with all registers as the SYSCALL left them (%rcx the return address,
 * %r11 the flags). This path changes no other process and takes no lock.
 */
ENTRY(ipc_entry_syscall)
	swapgs
	movq	%rsp, %gs:PCPU_SCRATCH
	movq	%gs:PCPU_KSTACK, %rsp
	pushq	%gs:PCPU_SCRATCH		/* user %rsp */
	swapgs
	pushq	%rbp				/* user %rbp */
	movq	16(%rsp), %rbp			/* the current process */
	popq	BPREG(%rbp)
	popq	SPREG(%rbp)
	movl	$KTS_SYSCALL, P_KERN_TRAP_STYLE(%rbp)
	movq	%rcx, PCREG(%rbp)
	movq	%r11, PSWREG(%rbp)
	cld

	movq	P_SHIM(%rbp), %r11
	testq	%r11, %r11
	jnz	syscall_shim_check

syscall_minix:
	movq	%rsi, %rcx			/* the call, as for the int entry */
	SAVE_FSGS_BASE(%rbp, %rsi)
	cmpl	$IPCVEC_UM, %edi
	je	ipc_entry_common
	cmpl	$KERVEC_UM, %edi
	je	kernel_call_entry_common

	/* unrecognized call number; restore user with error */
	movq	$-1, AXREG(%rbp)
	movq	%rbp, %rdi
	call	_C_LABEL(restore_user_context)

	/* %r11 is the shim entry. The SYSCALL came from the shim if the
	 * return address is in the same aligned region of FBSD_SHIM_SIZE
	 * bytes.
	 */
syscall_shim_check:
	xorq	%rcx, %r11
	shrq	$FBSD_SHIM_SHIFT, %r11
	jz	syscall_minix

	/* A FreeBSD system call: return to user mode at the shim entry. */
	pushq	$USER_DS_SELECTOR		/* ss */
	pushq	SPREG(%rbp)
	pushq	PSWREG(%rbp)
	pushq	$USER_CS_SELECTOR		/* cs */
	pushq	P_SHIM(%rbp)
	movq	PSWREG(%rbp), %r11
	movq	BPREG(%rbp), %rbp
	iretq

/*===========================================================================*/
/*			IPC and kernel call by int			     */
/*===========================================================================*/
/*
 * The int entry: %rax the endpoint, %rbx the message, %rcx the call.
 * A kernel call: %rax the message.
 */
ENTRY(ipc_entry_softint_orig)
	SAVE_PROCESS_CTX(0, KTS_INT_ORIG)
	jmp	ipc_entry_common

ENTRY(ipc_entry_softint_um)
	SAVE_PROCESS_CTX(0, KTS_INT_UM)
	jmp	ipc_entry_common

/* %rbp is the process; %rax, %rbx and %rcx are the arguments. */
ENTRY(ipc_entry_common)
	ALIGN_STACK
	movq	%rbp, %r12			/* the process */
	movq	%rax, %r13			/* endpoint */
	movq	%rbx, %r14			/* message */
	movq	%rcx, %r15			/* call */

	/* stop user process cycles; the big kernel lock, in shared mode if
	 * the call can use the fast path: context_stop_ipc(proc, call, endpoint) */
	movq	%rbp, %rdi
	movq	%r15, %rsi
	movq	%r13, %rdx
	xorl	%ebp, %ebp			/* for stack trace */
	call	_C_LABEL(context_stop_ipc)

	/* do_ipc(call, endpoint, message) */
	movq	%r15, %rdi
	movq	%r13, %rsi
	movq	%r14, %rdx
	call	_C_LABEL(do_ipc)

	movq	%rax, AXREG(%r12)
	jmp	_C_LABEL(switch_to_user)

ENTRY(kernel_call_entry_orig)
	SAVE_PROCESS_CTX(0, KTS_INT_ORIG)
	jmp	kernel_call_entry_common

ENTRY(kernel_call_entry_um)
	SAVE_PROCESS_CTX(0, KTS_INT_UM)
	jmp	kernel_call_entry_common

/* %rbp is the process; %rax is the message. */
ENTRY(kernel_call_entry_common)
	ALIGN_STACK
	movq	%rbp, %r12			/* the process */
	movq	%rax, %r13			/* message */

	/* stop user process cycles; the big kernel lock, in shared mode if
	 * the call is a copy: context_stop_kcall(proc, message) */
	movq	%rbp, %rdi
	movq	%rax, %rsi
	xorl	%ebp, %ebp			/* for stack trace */
	call	_C_LABEL(context_stop_kcall)

	/* kernel_call(message, process) */
	movq	%r13, %rdi
	movq	%r12, %rsi
	call	_C_LABEL(kernel_call)

	jmp	_C_LABEL(switch_to_user)

/*===========================================================================*/
/*				exceptions				     */
/*===========================================================================*/
/*
 * The vector handlers push an error code (0 if the CPU does not push one)
 * and the vector number, then jump here. The stack then has the vector,
 * the error code and the frame of the CPU: struct exception_frame.
 */
	.balign 16
exception_entry:
	TEST_INT_IN_KERNEL(16, exception_entry_nested)

exception_entry_from_user:
	SAVE_PROCESS_CTX(16, KTS_INT_HARD)
	movq	%rsp, %r12			/* the exception frame */
	ALIGN_STACK

	/* stop user process cycles; the big kernel lock, in shared mode if
	 * the page fault can use it: context_stop_exception(proc, vector) */
	movq	%rbp, %rdi
	movl	(%r12), %esi
	xorl	%ebp, %ebp			/* for stack trace */
	call	_C_LABEL(context_stop_exception)

	/* exception_handler(0, frame): not a nested exception */
	xorl	%edi, %edi
	movq	%r12, %rsi
	call	_C_LABEL(exception_handler)

	jmp	_C_LABEL(switch_to_user)

exception_entry_nested:
	PUSH_ALL
	movq	%rsp, %rbx
	leaq	PUSH_ALL_SIZE(%rsp), %rsi	/* the exception frame */
	movl	$1, %edi			/* a nested exception */
	ALIGN_STACK
	call	_C_LABEL(exception_handler)
	movq	%rbx, %rsp
	POP_ALL

	/* remove the vector and the error code */
	addq	$16, %rsp
	/* resume execution at the point of exception */
	iretq

#define EXCEPTION_ERR_CODE(vector)	\
	pushq	$vector			;\
	jmp	exception_entry

#define EXCEPTION_NO_ERR_CODE(vector)	\
	pushq	$0			;\
	EXCEPTION_ERR_CODE(vector)

LABEL(divide_error)
	EXCEPTION_NO_ERR_CODE(DIVIDE_VECTOR)

LABEL(single_step_exception)
	EXCEPTION_NO_ERR_CODE(DEBUG_VECTOR)

LABEL(nmi)
#ifndef USE_WATCHDOG
	EXCEPTION_NO_ERR_CODE(NMI_VECTOR)
#else
	/*
	 * The NMI of the watchdog can come at any instruction, also at the
	 * first instructions of the SYSCALL entry, before the entry changes
	 * to the kernel stack. Thus the NMI gate uses its own stack (IST 1,
	 * see tss_init()). The cpu id is at the top of this stack, as on the
	 * kernel stack. The handler does not use %gs.
	 *
	 * Save all general registers, call nmi_watchdog_handler(frame) and
	 * continue at the interrupted instruction: in user mode the same
	 * process continues.
	 */
	PUSH_ALL
	cld
	movq	%rsp, %rdi			/* struct nmi_frame */
	movq	%rsp, %rbx
	ALIGN_STACK
	call	_C_LABEL(nmi_watchdog_handler)
	movq	%rbx, %rsp
	POP_ALL
	iretq
#endif

LABEL(breakpoint_exception)
	EXCEPTION_NO_ERR_CODE(BREAKPOINT_VECTOR)

LABEL(overflow)
	EXCEPTION_NO_ERR_CODE(OVERFLOW_VECTOR)

LABEL(bounds_check)
	EXCEPTION_NO_ERR_CODE(BOUNDS_VECTOR)

LABEL(inval_opcode)
	EXCEPTION_NO_ERR_CODE(INVAL_OP_VECTOR)

LABEL(copr_not_available)
	TEST_INT_IN_KERNEL(0, copr_not_available_in_kernel)
	SAVE_PROCESS_CTX(0, KTS_INT_HARD)
	ALIGN_STACK
	movq	%rbp, %r12
	/* stop user process cycles */
	movq	%rbp, %rdi
	xorl	%ebp, %ebp
	call	_C_LABEL(context_stop)
	call	_C_LABEL(copr_not_available_handler)
	/* reached when the process cannot continue */
	jmp	_C_LABEL(switch_to_user)

copr_not_available_in_kernel:
	pushq	$0
	pushq	$COPROC_NOT_VECTOR
	jmp	exception_entry_nested

LABEL(double_fault)
	EXCEPTION_ERR_CODE(DOUBLE_FAULT_VECTOR)

LABEL(copr_seg_overrun)
	EXCEPTION_NO_ERR_CODE(COPROC_SEG_VECTOR)

LABEL(inval_tss)
	EXCEPTION_ERR_CODE(INVAL_TSS_VECTOR)

LABEL(segment_not_present)
	EXCEPTION_ERR_CODE(SEG_NOT_VECTOR)

LABEL(stack_exception)
	EXCEPTION_ERR_CODE(STACK_FAULT_VECTOR)

LABEL(general_protection)
	EXCEPTION_ERR_CODE(PROTECTION_VECTOR)

LABEL(page_fault)
	EXCEPTION_ERR_CODE(PAGE_FAULT_VECTOR)

LABEL(copr_error)
	EXCEPTION_NO_ERR_CODE(COPROC_ERR_VECTOR)

LABEL(alignment_check)
	EXCEPTION_ERR_CODE(ALIGNMENT_CHECK_VECTOR)

LABEL(machine_check)
	EXCEPTION_NO_ERR_CODE(MACHINE_CHECK_VECTOR)

LABEL(simd_exception)
	EXCEPTION_NO_ERR_CODE(SIMD_EXCEPTION_VECTOR)

/*===========================================================================*/
/*				return to user mode			     */
/*===========================================================================*/

/*
 * void restore_user_context_syscall(struct proc *p);
 * Return with SYSRETQ. The kernel restores %rax and %rbx; it clears the
 * other registers that the user stub does not save, so that no kernel data
 * goes to user mode.
 */
ENTRY(restore_user_context_syscall)
	movq	%rdi, %rbp
	movq	PCREG(%rbp), %rcx		/* SYSRETQ loads %rip from %rcx */
	movq	PSWREG(%rbp), %r11		/* and RFLAGS from %r11 */
	movq	AXREG(%rbp), %rax		/* trap return value */
	movq	BXREG(%rbp), %rbx		/* secondary return value */
	movq	SPREG(%rbp), %rsp
	xorl	%edx, %edx
	xorl	%esi, %esi
	xorl	%edi, %edi
	xorl	%r8d, %r8d
	xorl	%r9d, %r9d
	xorl	%r10d, %r10d
	xorl	%r12d, %r12d
	xorl	%r13d, %r13d
	xorl	%r14d, %r14d
	xorl	%r15d, %r15d
	xorl	%ebp, %ebp
	sysretq

/*
 * void restore_user_context_int(struct proc *p);
 * Return with IRETQ: restore the full context of the process.
 */
ENTRY(restore_user_context_int)
	movq	%rdi, %rbp

	/* make the frame for iretq */
	pushq	$USER_DS_SELECTOR		/* ss */
	pushq	SPREG(%rbp)
	pushq	PSWREG(%rbp)
	pushq	$USER_CS_SELECTOR		/* cs */
	pushq	PCREG(%rbp)

	RESTORE_GP_REGS(%rbp)
	movq	BPREG(%rbp), %rbp

	iretq	/* continue process */

#ifdef CONFIG_SMP
/*===========================================================================*/
/*				AP start				     */
/*===========================================================================*/
/*
 * An application processor comes here from the trampoline in 64-bit mode,
 * with the boot page table of head.S and the GDT of the trampoline. Only
 * one AP starts at a time: it uses the boot stack until smp_ap_boot()
 * changes to the kernel stack of the AP.
 */
ENTRY(startup_ap_64)
	movabsq	$_C_LABEL(k_boot_stktop), %rsp
	xorl	%ebp, %ebp
	pushq	$0
	popfq
	/* Load the GDT, the IDT, the TSS of the AP and its SYSCALL MSRs. */
	call	_C_LABEL(prot_load_selectors)
	jmp	_C_LABEL(smp_ap_boot)
#endif

/*===========================================================================*/
/*				data					     */
/*===========================================================================*/

	.data
	.short	0x526F	/* this must be the first data entry (magic #) */

	.bss
/*
 * Each stack is aligned to K_STACK_SIZE, and its top word is the cpu id
 * (0), as the cpuid macro expects. The stack starts below the reserved
 * words.
 */
	.balign	K_STACK_SIZE
k_initial_stack:
	.space	K_STACK_SIZE - X86_STACK_TOP_RESERVED
LABEL(k_initial_stktop)
	.space	X86_STACK_TOP_RESERVED

k_boot_stack:
	.space	K_STACK_SIZE
LABEL(k_boot_stktop)	/* top of kernel stack */

	.balign K_STACK_SIZE
LABEL(k_stacks_start)

/* two stacks for each cpu, one for data, other as a sandbox */
	.space	2 * (K_STACK_SIZE * CONFIG_MAX_CPUS)

LABEL(k_stacks_end)
