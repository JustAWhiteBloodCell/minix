#include <machine/asm.h>
#include <ucontextoffsets.h>

IMPORT(getuctx)
IMPORT(setuctx)
IMPORT(resumecontext)
IMPORT(__errno)

/* int getcontext(ucontext_t *ucp)
 *	Initialise the structure pointed to by ucp to the current user context
 *	of the calling thread. The context keeps the callee-saved registers,
 *	the stack pointer and the return address: setcontext() continues as if
 *	this call returned 0. */
ENTRY(getcontext)
ENTRY(_getcontext)
	testq	%rdi, %rdi		/* ucp == NULL? */
	jnz	3f
	subq	$8, %rsp		/* align the stack for the call */
	call	PIC_PLT(_C_LABEL(__errno))
	addq	$8, %rsp
	movl	$EFAULT, (%rax)
	movl	$-1, %eax
	ret
3:	/* If the process wants the FPU state or the signal mask, get them
	 * from PM and the kernel. */
	movl	UC_FLAGS(%rdi), %eax
	andl	$(_UC_IGNFPU|_UC_IGNSIGM), %eax
	cmpl	$(_UC_IGNFPU|_UC_IGNSIGM), %eax
	jz	5f
	pushq	%rdi			/* keep ucp; aligns the stack */
	call	PIC_PLT(_C_LABEL(getuctx))	/* getuctx(ucp) */
	popq	%rdi
5:	/* Save the context */
	movq	(%rsp), %rax		/* return address */
	movq	%rax, PC(%rdi)
	leaq	8(%rsp), %rax		/* stack pointer after the return */
	movq	%rax, SP(%rdi)
	movq	%rbx, RBX(%rdi)
	movq	%rbp, RBP(%rdi)
	movq	%r12, R12(%rdi)
	movq	%r13, R13(%rdi)
	movq	%r14, R14(%rdi)
	movq	%r15, R15(%rdi)
	movl	$MCF_MAGIC, MAGIC(%rdi)
	xorl	%eax, %eax		/* Return 0 */
	ret

/* int setcontext(const ucontext_t *ucp)
 *	Restore the user context pointed to by ucp. A successful call to
 *	setcontext does not return. The argument registers are restored too,
 *	because makecontext() puts the arguments of the function there. */
WEAK_ALIAS(setcontext, _sys_setcontext)
ENTRY(_sys_setcontext)
	testq	%rdi, %rdi		/* ucp == NULL? */
	jnz	3f
	movl	$EFAULT, %esi
0:	pushq	%rsi			/* keep errno; aligns the stack */
	call	PIC_PLT(_C_LABEL(__errno))
	popq	%rsi
	movl	%esi, (%rax)
	movl	$-1, %eax
	ret
3:	cmpl	$MCF_MAGIC, MAGIC(%rdi)	/* is the context valid? */
	jz	4f
	movl	$EINVAL, %esi
	jmp	0b
4:	movl	UC_FLAGS(%rdi), %eax
	andl	$(_UC_IGNFPU|_UC_IGNSIGM), %eax
	cmpl	$(_UC_IGNFPU|_UC_IGNSIGM), %eax
	jz	5f
	pushq	%rdi			/* keep ucp; aligns the stack */
	call	PIC_PLT(_C_LABEL(setuctx))	/* setuctx(ucp) */
	popq	%rdi
5:	/* Restore the registers */
	movq	RBX(%rdi), %rbx
	movq	RBP(%rdi), %rbp
	movq	R12(%rdi), %r12
	movq	R13(%rdi), %r13
	movq	R14(%rdi), %r14
	movq	R15(%rdi), %r15
	movq	RSI(%rdi), %rsi
	movq	RDX(%rdi), %rdx
	movq	RCX(%rdi), %rcx
	movq	R8(%rdi), %r8
	movq	R9(%rdi), %r9
	movq	SP(%rdi), %rsp
	movq	PC(%rdi), %r11
	movq	RDI(%rdi), %rdi
	xorl	%eax, %eax		/* Return 0 */
	jmp	*%r11

/* void ctx_start(void)
 *	The first code of a context from makecontext(). %rbx holds the
 *	function, %r12 the ucontext, and the argument registers and the stack
 *	hold the arguments of the function. When the function returns,
 *	resumecontext(ucp) starts the next context or exits. */
ENTRY(ctx_start)
	call	*%rbx			/* func(arg1, ..., argn) */
	movq	%r12, %rdi
	call	PIC_PLT(_C_LABEL(resumecontext))	/* resumecontext(ucp) */
	hlt				/* never reached */
