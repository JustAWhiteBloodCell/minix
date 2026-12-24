/*
 * fbsd_start: a static FreeBSD/amd64 program without a C library
 * (docs/freebsd-compat.md, step 0). It checks:
 *
 *  - the brand: VFS starts it with the FreeBSD shim because of its ABI
 *    note "FreeBSD", and it does not run as a MINIX program;
 *  - the start state of FreeBSD: %rdi points to argc, which is at %rsp;
 *    %rsp is 8 above a multiple of 16, as after a call (the start code of
 *    the FreeBSD libc does not align it, and its functions use aligned SSE
 *    instructions on the stack); argv[0] points to the name of the program, "./fbsd_start";
 *    the aux vector has the FreeBSD entries AT_PAGESZ, AT_OSRELDATE and
 *    AT_PS_STRINGS;
 *  - the system call ABI of FreeBSD through the kernel redirect and the
 *    shim: the result in %rax with the carry flag clear; an error as a
 *    positive FreeBSD errno in %rax with the carry flag set; ENOSYS (78) for
 *    a call without a handler; the indirect call syscall(2); all registers
 *    except %rax, %rcx and %r11 keep their values, also %rdx and the red
 *    zone below %rsp.
 *
 * The harness runs it with arguments of different lengths, so that the
 * frame from libc has both alignments.
 *
 * Root causes that it shows if it fails: VFS moves the frame to align the
 * stack pointer, and must correct the addresses in it (align_stack in
 * minix/servers/vfs/exec.c); the kernel sends a SYSCALL of a
 * process with a shim to the shim only if the return address is outside
 * the region of the shim (ipc_entry_syscall in mpx.S); the shim keeps the
 * registers of the program (entry.S of minix/compat/fbsdshim).
 *
 * It writes "FAIL: step N" for the first check that fails and exits with
 * status 1, else it writes "fbsd_start: PASS" and exits with status 0.
 */

#define SYS_exit	1
#define SYS_write	4
#define SYS_getpid	20
#define SYS_syscall	0
#define SYS_none	599

#define AT_NULL		0
#define AT_PAGESZ	6
#define AT_OSRELDATE	18
#define AT_PS_STRINGS	32

#define EBADF		9
#define ENOSYS		78

#define STEP(n)		movl $n, step(%rip)

	.section .note.tag, "a", @note
	.balign	4
	.long	8			/* namesz */
	.long	4			/* descsz */
	.long	1			/* NT_FREEBSD_ABI_TAG */
	.asciz	"FreeBSD"
	.long	1500000			/* __FreeBSD_version */

	.data
step:	.long	0
seen:	.long	0
msg_pass:
	.ascii	"fbsd_start: PASS\n"
msg_pass_len = . - msg_pass
msg_fail:
	.ascii	"FAIL: step "
digits:	.ascii	"00\n"
msg_fail_len = . - msg_fail
msg_x:	.ascii	"x"

	.text
	.globl	_start
_start:
	/* The start state. */
	STEP(1)
	cmpq	%rsp, %rdi
	jne	fail
	STEP(2)
	movq	(%rdi), %rcx		/* argc */
	testq	%rcx, %rcx
	jz	fail
	STEP(3)
	movq	8(%rdi), %rax		/* argv[0] */
	testq	%rax, %rax
	jz	fail
	STEP(18)
	movq	%rsp, %r11
	andq	$15, %r11
	cmpq	$8, %r11
	jne	fail
	STEP(19)
	cmpb	$'.', (%rax)
	jne	fail
	cmpb	$'/', 1(%rax)
	jne	fail

	/* Find the aux vector: after argv, its NULL, envp and its NULL. */
	leaq	16(%rdi,%rcx,8), %rsi	/* envp */
1:	movq	(%rsi), %rax
	addq	$8, %rsi
	testq	%rax, %rax
	jnz	1b
2:	movq	(%rsi), %rax		/* a_type */
	movq	8(%rsi), %rdx		/* a_v */
	addq	$16, %rsi
	cmpq	$AT_NULL, %rax
	je	3f
	cmpq	$AT_PAGESZ, %rax
	jne	4f
	STEP(4)
	cmpq	$4096, %rdx
	jne	fail
	orl	$1, seen(%rip)
4:	cmpq	$AT_OSRELDATE, %rax
	jne	5f
	STEP(5)
	cmpq	$1500000, %rdx
	jb	fail
	orl	$2, seen(%rip)
5:	cmpq	$AT_PS_STRINGS, %rax
	jne	2b
	STEP(6)
	testq	%rdx, %rdx
	jz	fail
	orl	$4, seen(%rip)
	jmp	2b
3:	STEP(7)
	cmpl	$7, seen(%rip)
	jne	fail

	/* A call that works keeps the other registers and the red zone. */
	STEP(8)
	movq	$0x1111111111111111, %rbx
	movq	$0x2222222222222222, %rbp
	movq	$0x3333333333333333, %r8
	movq	$0x4444444444444444, %r9
	movq	$0x5555555555555555, %r10
	movq	$0x6666666666666666, %r12
	movq	$0x7777777777777777, %r13
	movq	$0x8888888888888888, %r14
	movq	$0x9999999999999999, %r15
	movq	$0xabcdabcdabcdabcd, %rax
	movq	%rax, -8(%rsp)
	movq	%rax, -128(%rsp)
	movl	$SYS_write, %eax
	movl	$1, %edi
	leaq	msg_x(%rip), %rsi
	movl	$1, %edx
	syscall
	jc	fail
	STEP(9)
	cmpq	$1, %rax
	jne	fail
	STEP(10)
	cmpl	$1, %edi
	jne	fail
	leaq	msg_x(%rip), %rax
	cmpq	%rax, %rsi
	jne	fail
	cmpq	$1, %rdx
	jne	fail
	STEP(11)
	movq	$0x1111111111111111, %rax
	cmpq	%rax, %rbx
	jne	fail
	movq	$0x2222222222222222, %rax
	cmpq	%rax, %rbp
	jne	fail
	movq	$0x3333333333333333, %rax
	cmpq	%rax, %r8
	jne	fail
	movq	$0x4444444444444444, %rax
	cmpq	%rax, %r9
	jne	fail
	movq	$0x5555555555555555, %rax
	cmpq	%rax, %r10
	jne	fail
	movq	$0x6666666666666666, %rax
	cmpq	%rax, %r12
	jne	fail
	movq	$0x7777777777777777, %rax
	cmpq	%rax, %r13
	jne	fail
	movq	$0x8888888888888888, %rax
	cmpq	%rax, %r14
	jne	fail
	movq	$0x9999999999999999, %rax
	cmpq	%rax, %r15
	jne	fail
	STEP(12)
	movq	$0xabcdabcdabcdabcd, %rax
	cmpq	%rax, -8(%rsp)
	jne	fail
	cmpq	%rax, -128(%rsp)
	jne	fail

	/* An error: EBADF with the carry flag. */
	STEP(13)
	movl	$SYS_write, %eax
	movl	$99, %edi
	leaq	msg_x(%rip), %rsi
	movl	$1, %edx
	syscall
	jnc	fail
	STEP(14)
	cmpq	$EBADF, %rax
	jne	fail

	/* A call without a handler: ENOSYS. */
	STEP(15)
	movl	$SYS_none, %eax
	syscall
	jnc	fail
	cmpq	$ENOSYS, %rax
	jne	fail

	/* The indirect call: syscall(SYS_write, 1, "x", 1). */
	STEP(16)
	movl	$SYS_syscall, %eax
	movl	$SYS_write, %edi
	movl	$1, %esi
	leaq	msg_x(%rip), %rdx
	movl	$1, %r10d
	syscall
	jc	fail
	cmpq	$1, %rax
	jne	fail

	/* getpid: a call to PM. */
	STEP(17)
	movl	$SYS_getpid, %eax
	syscall
	jc	fail
	testq	%rax, %rax
	jle	fail

	movl	$SYS_write, %eax
	movl	$1, %edi
	leaq	msg_pass(%rip), %rsi
	movl	$msg_pass_len, %edx
	syscall
	movl	$SYS_exit, %eax
	xorl	%edi, %edi
	syscall
	hlt

fail:
	movl	step(%rip), %eax
	movl	$10, %ecx
	xorl	%edx, %edx
	divl	%ecx
	addb	$'0', %al
	addb	$'0', %dl
	movb	%al, digits(%rip)
	movb	%dl, digits+1(%rip)
	movl	$SYS_write, %eax
	movl	$1, %edi
	leaq	msg_fail(%rip), %rsi
	movl	$msg_fail_len, %edx
	syscall
	movl	$SYS_exit, %eax
	movl	$1, %edi
	syscall
	hlt

	.section .note.GNU-stack, "", @progbits
