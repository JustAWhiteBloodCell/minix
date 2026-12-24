/*
 * The entry of the FreeBSD shim and its signal trampoline.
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

#include "shim_asm.h"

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

	/* Below the frame: a mark (SHIM_FRAME_MARK, then the address of the
	 * frame), with which the signal handler of the shim finds the frame
	 * after a fault in the shim (sys_signal.c).
	 */
	movq	%rsp, %rdi
	movq	%rsp, %rbp
	pushq	%rdi
	movabsq	$SHIM_FRAME_MARK, %rax
	pushq	%rax

	/* The child of posix_spawn(3) runs on a stack of some kilobytes that
	 * the program gives (rfork with RFSPAWN): there the shim uses its
	 * own stack (shim_spawn_stack, sys_exec.c).
	 */
	movq	_C_LABEL(shim_spawn_stack)(%rip), %rax
	testq	%rax, %rax
	jz	1f
	movq	%rax, %rsp
1:	andq	$-16, %rsp
	cld
	call	_C_LABEL(shim_syscall)

	/* After a fault in the shim, the signal handler of the shim continues
	 * here with %rbp at the frame. Remove the mark: a later call that
	 * uses more stack must not find it in memory that it did not set.
	 */
	.globl	shim_fault_return
shim_fault_return:
	movq	$0, -16(%rbp)
	movq	%rbp, %rsp

	popq	%rax			/* the result */
	addq	$8, %rsp		/* the call number */
	popq	%rdi
	popq	%rsi
	popq	%rdx
	popq	%r10
	popq	%r8
	popq	%r9
	popq	%r11			/* the stack pointer of the program */
	addq	$8, %rsp		/* the second result */
	popq	%r15
	popq	%r14
	popq	%r13
	popq	%r12
	popq	%rbp
	popq	%rbx

	/* Now %rsp points to the flags and the return address. Go to the
	 * stack of the program (which a call can change), below its red
	 * zone, and put the flags there for popfq. Read the return address
	 * first: the push can write over it.
	 */
	leaq	-128(%r11), %r11
	xchgq	%r11, %rsp
	movq	8(%r11), %rcx		/* the return address */
	pushq	(%r11)			/* the flags */
	popfq
	leaq	128(%rsp), %rsp		/* does not change the flags */
	jmp	*%rcx

/*
 * The signal trampoline of FreeBSD (sys/amd64/amd64/sigtramp.S of FreeBSD),
 * with the same bytes: unwinders find signal frames by these bytes. The
 * shim copies it to the signal page (sys_signal.c), which is outside the
 * region of the shim: the kernel then sends its sigreturn call to the shim
 * as a FreeBSD call. %rsp points to struct sigframe of FreeBSD.
 */
	.globl	shim_sigcode, shim_sigcode_end
shim_sigcode:
	call	*0(%rsp)		/* sf_ahu: the handler */
	lea	16(%rsp), %rdi		/* sf_uc */
	pushq	$0			/* a return address that is not used */
	movq	$417, %rax		/* SYS_sigreturn */
	syscall
0:	hlt
	jmp	0b
shim_sigcode_end:

/*
 * void shim_sigjump(void *sf, int sig, void *si, void *uc, void *sigcode)
 * Start the trampoline at 'sigcode' with %rsp at 'sf' and the arguments of
 * the handler in %rdi, %rsi and %rdx. It does not return.
 */
ENTRY(shim_sigjump)
	movq	%rdi, %rsp
	movl	%esi, %edi
	movq	%rdx, %rsi
	movq	%rcx, %rdx
	jmp	*%r8

/*
 * void shim_sigret(void)
 * The return address of the MINIX signal handler of the shim, which does
 * not return: it ends with PM_SIGRETURN.
 */
ENTRY(shim_sigret)
	ud2

	.section .note.GNU-stack,"",%progbits
