#ifndef __SCONST_H__
#define __SCONST_H__

#include "kernel/const.h"
#include "kernel/procoffsets.h"

/*
 * In long mode the CPU always pushes SS, RSP, RFLAGS, CS and RIP on a trap
 * (5 words). The entry code of an exception pushes an error code (or 0) and
 * the vector number above them.
 *
 * The frame of the CPU, from the stack pointer after the trap:
 */
#define IFRAME_RIP	0
#define IFRAME_CS	8
#define IFRAME_RFLAGS	16
#define IFRAME_RSP	24
#define IFRAME_SS	32
#define IFRAME_SIZE	40

/*
 * The kernel stack of a CPU has the current process pointer at its top,
 * directly above the frame of the CPU. CURR_PROC_PTR is the offset of the
 * pointer from the stack pointer after a trap from user mode.
 */
#define CURR_PROC_PTR		IFRAME_SIZE

/*
 * Test if the trap came from the kernel. displ is the offset of the frame of
 * the CPU from %rsp. The kernel code selector has the lower 3 bits zero.
 */
#define TEST_INT_IN_KERNEL(displ, label)	\
	cmpq	$KERN_CS_SELECTOR, (IFRAME_CS + displ)(%rsp)	;\
	je	label				;

/*
 * Save the general registers to the process structure. pptr must not be one
 * of the saved registers that is still live, the caller saves it first.
 */
#define SAVE_GP_REGS(pptr)	\
	mov	%rax, AXREG(pptr)		;\
	mov	%rcx, CXREG(pptr)		;\
	mov	%rdx, DXREG(pptr)		;\
	mov	%rbx, BXREG(pptr)		;\
	mov	%rsi, SIREG(pptr)		;\
	mov	%rdi, DIREG(pptr)		;\
	mov	%r8, R8REG(pptr)		;\
	mov	%r9, R9REG(pptr)		;\
	mov	%r10, R10REG(pptr)		;\
	mov	%r11, R11REG(pptr)		;\
	mov	%r12, R12REG(pptr)		;\
	mov	%r13, R13REG(pptr)		;\
	mov	%r14, R14REG(pptr)		;\
	mov	%r15, R15REG(pptr)		;

#define RESTORE_GP_REGS(pptr)	\
	mov	AXREG(pptr), %rax		;\
	mov	CXREG(pptr), %rcx		;\
	mov	DXREG(pptr), %rdx		;\
	mov	BXREG(pptr), %rbx		;\
	mov	SIREG(pptr), %rsi		;\
	mov	DIREG(pptr), %rdi		;\
	mov	R8REG(pptr), %r8		;\
	mov	R9REG(pptr), %r9		;\
	mov	R10REG(pptr), %r10		;\
	mov	R11REG(pptr), %r11		;\
	mov	R12REG(pptr), %r12		;\
	mov	R13REG(pptr), %r13		;\
	mov	R14REG(pptr), %r14		;\
	mov	R15REG(pptr), %r15		;

/*
 * Copy the frame of the CPU to the process structure. displ is the offset of
 * the frame from %rsp. tmp is a free register.
 */
#define SAVE_TRAP_CTX(displ, pptr, tmp)			\
	mov	(IFRAME_RIP + displ)(%rsp), tmp		;\
	mov	tmp, PCREG(pptr)			;\
	mov	(IFRAME_CS + displ)(%rsp), tmp		;\
	mov	tmp, CSREG(pptr)			;\
	mov	(IFRAME_RFLAGS + displ)(%rsp), tmp	;\
	mov	tmp, PSWREG(pptr)			;\
	mov	(IFRAME_RSP + displ)(%rsp), tmp		;\
	mov	tmp, SPREG(pptr)			;\
	mov	(IFRAME_SS + displ)(%rsp), tmp		;\
	mov	tmp, SSREG(pptr)

/*
 * Save the bases of %fs and %gs of the user process, if the process can
 * change them itself (CR4.FSGSBASE, see fsgsbase_init()). load_tls()
 * loads them again before the process runs.
 */
#define SAVE_FSGS_BASE(pptr, tmp) \
	cmpl	$0, _C_LABEL(fsgsbase_on)(%rip)		;\
	je	8f					;\
	rdfsbase tmp					;\
	mov	tmp, P_TLS_BASE(pptr)			;\
	rdgsbase tmp					;\
	mov	tmp, P_GS_BASE(pptr)			;\
8:

/*
 * Save the context of the interrupted user process to its process
 * structure. The macro uses %rbp as the process pointer: it pushes %rbp to
 * get a free register, and saves the value of the user later.
 *
 * displ is the offset of the frame of the CPU from %rsp at the start of the
 * macro. Exceptions push 2 words (the error code and the vector).
 *
 * On exit, %rbp has the process pointer.
 */
#define SAVE_PROCESS_CTX(displ, trapcode) \
	cld			/* the C code expects DF = 0 */	;\
	push	%rbp					;\
	mov	(CURR_PROC_PTR + 8 + displ)(%rsp), %rbp	;\
	SAVE_GP_REGS(%rbp)				;\
	movl	$trapcode, P_KERN_TRAP_STYLE(%rbp)	;\
	pop	%rsi		/* the %rbp of the user */	;\
	mov	%rsi, BPREG(%rbp)			;\
	SAVE_TRAP_CTX(displ, %rbp, %rsi)		;\
	SAVE_FSGS_BASE(%rbp, %rsi)

/*
 * Push and pop all general registers, for traps that come from the kernel.
 * The 15 registers and the padding keep the stack aligned to 16 bytes.
 */
#define PUSH_ALL			\
	sub	$8, %rsp		;\
	push	%rax			;\
	push	%rcx			;\
	push	%rdx			;\
	push	%rbx			;\
	push	%rbp			;\
	push	%rsi			;\
	push	%rdi			;\
	push	%r8			;\
	push	%r9			;\
	push	%r10			;\
	push	%r11			;\
	push	%r12			;\
	push	%r13			;\
	push	%r14			;\
	push	%r15			;

#define POP_ALL				\
	pop	%r15			;\
	pop	%r14			;\
	pop	%r13			;\
	pop	%r12			;\
	pop	%r11			;\
	pop	%r10			;\
	pop	%r9			;\
	pop	%r8			;\
	pop	%rdi			;\
	pop	%rsi			;\
	pop	%rbp			;\
	pop	%rbx			;\
	pop	%rdx			;\
	pop	%rcx			;\
	pop	%rax			;\
	add	$8, %rsp		;

#define PUSH_ALL_SIZE	(16 * 8)

/*
 * Prepare the return from an interrupt that came while the CPU was idle in
 * halt_cpu(). Use after PUSH_ALL: the frame of the CPU is above the saved
 * registers.
 *
 * Clear IF, so that halt_cpu() returns with interrupts disabled. And if the
 * saved RIP is the hlt instruction itself, move it past the hlt. Otherwise
 * iretq executes hlt again with interrupts disabled, and the CPU stops
 * forever. Real hardware saves the address after the hlt, but KVM can
 * deliver the interrupt with the address of the hlt.
 */
/*
 * Start the handling of an interrupt that came while the CPU was in kernel
 * mode, which must be in halt_cpu(). Use after PUSH_ALL, with the stack
 * pointer of PUSH_ALL in %rbx. kernel_int_check() makes sure of the location.
 */
#define IDLE_INT_ENTRY						\
	movq	(PUSH_ALL_SIZE + IFRAME_RIP)(%rbx), %rdi		;\
	call	_C_LABEL(kernel_int_check)				;\
	call	_C_LABEL(context_stop_idle)				;

#define IDLE_INT_RETURN_FIXUP						\
	andq	$~IF_MASK, (PUSH_ALL_SIZE + IFRAME_RFLAGS)(%rsp)	;\
	leaq	_C_LABEL(halt_cpu_hlt)(%rip), %rax			;\
	cmpq	%rax, (PUSH_ALL_SIZE + IFRAME_RIP)(%rsp)		;\
	jne	1f							;\
	incq	(PUSH_ALL_SIZE + IFRAME_RIP)(%rsp) /* hlt is one byte */;\
1:

#endif /* __SCONST_H__ */
