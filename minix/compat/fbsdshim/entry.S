/*
 * The entry of the FreeBSD shim and its MINIX IPC call.
 *
 * A FreeBSD program makes a system call with SYSCALL: %rax the number, the
 * arguments in %rdi, %rsi, %rdx, %r10, %r8 and %r9, more on the stack. The
 * kernel continues the process at shim_entry with all registers as the
 * SYSCALL left them: %rcx the return address, %r11 the flags. The shim
 * returns the result in %rax (and %rdx), with the carry flag set on an
 * error, and keeps all other registers except %rcx and %r11, as FreeBSD
 * does.
 */
#include <minix/ipcconst.h>
#include <machine/asm.h>

/* The frame is struct shim_frame (shim.h). */

ENTRY(shim_entry)
	leaq	-128(%rsp), %rsp	/* keep the red zone of the program */
	pushq	%rcx			/* the return address */
	pushq	%r11			/* the flags */
	pushq	%rbx
	pushq	%rbp
	pushq	%r12
	pushq	%r13
	pushq	%r14
	pushq	%r15

	/* struct shim_frame */
	leaq	(8 * 8 + 128)(%rsp), %rcx
	pushq	$0			/* the second result */
	pushq	%rcx			/* the stack pointer of the program */
	pushq	%r9
	pushq	%r8
	pushq	%r10
	pushq	%rdx
	pushq	%rsi
	pushq	%rdi
	pushq	%rax			/* the call number */
	pushq	%rax			/* the result */

	movq	%rsp, %rdi
	movq	%rsp, %rbp
	andq	$-16, %rsp
	cld
	call	_C_LABEL(shim_syscall)	/* the FreeBSD errno, or 0 */
	movq	%rbp, %rsp

	movl	%eax, %ecx
	popq	%rax			/* the result */
	addq	$8, %rsp		/* the call number */
	popq	%rdi
	popq	%rsi
	popq	%rdx
	popq	%r10
	popq	%r8
	popq	%r9
	addq	$16, %rsp		/* the stack pointer, the second result */
	popq	%r15
	popq	%r14
	popq	%r13
	popq	%r12
	popq	%rbp
	popq	%rbx
	popq	%r11			/* the flags */
	andq	$~1, %r11		/* the carry flag tells an error */
	testl	%ecx, %ecx
	jz	1f
	orq	$1, %r11
1:	popq	%rcx			/* the return address */
	pushq	%r11
	popfq
	leaq	128(%rsp), %rsp		/* does not change the flags */
	jmp	*%rcx

/*
 * int shim_ipc_sendrec(endpoint_t endpoint, message *msg)
 * The SYSCALL entry of MINIX IPC, as in usermapped_glo_ipc.S of the kernel.
 * The kernel takes it as a MINIX call because it comes from the shim.
 */
ENTRY(shim_ipc_sendrec)
	pushq	%rbp
	movq	%rsp, %rbp
	pushq	%rbx
	pushq	%r12
	pushq	%r13
	pushq	%r14
	pushq	%r15
	movl	%edi, %eax		/* the endpoint */
	movq	%rsi, %rbx		/* the message */
	movl	$SENDREC, %esi
	movl	$IPCVEC_UM, %edi
	syscall
	popq	%r15
	popq	%r14
	popq	%r13
	popq	%r12
	popq	%rbx
	popq	%rbp
	ret

	.section .note.GNU-stack,"",%progbits
