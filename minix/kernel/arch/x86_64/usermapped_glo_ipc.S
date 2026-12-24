/*
 * The IPC routines that the kernel maps into each process. libc calls them
 * through minix_kerninfo.minix_ipcvecs. The arguments come in %rdi, %rsi
 * and %rdx (System V ABI).
 */
#include <minix/ipcconst.h>
#include <machine/asm.h>

/* Put the following functions in the section ".usermapped_glo". */
#undef _ENTRY
#define _ENTRY(x) \
	_ALIGN_TEXT; .globl x; .type x,@function; x:

.section .usermapped_glo, "wax", @progbits

/*
 * The int entry restores the full context of the process, except %rax (the
 * result) and %rbx (the status).
 *   %rax	the endpoint (SENDA: the count; kernel call: the message)
 *   %rbx	the message (SENDA: the table)
 *   %rcx	the call
 *
 * The SYSCALL entry restores only %rsp, %rip, RFLAGS, %rax and %rbx: the
 * routine saves the callee-saved registers on the stack.
 *   %edi	the vector (IPCVEC_UM or KERVEC_UM)
 *   %rax, %rbx	as for the int entry
 *   %esi	the call
 */
#define IPCFUNC(name, SETARGS, VEC, POSTTRAP)				 \
ENTRY(usermapped_ ## name ## _softint)					;\
	pushq	%rbp							;\
	movq	%rsp, %rbp						;\
	pushq	%rbx							;\
	pushq	%rdx		/* the status pointer of receive */	;\
	SETARGS								;\
	movl	%esi, %ecx						;\
	int	$VEC		/* trap to the kernel */		;\
	popq	%rdx							;\
	POSTTRAP							;\
	popq	%rbx							;\
	popq	%rbp							;\
	ret								;\
ENTRY(usermapped_ ## name ## _syscall)					;\
	pushq	%rbp							;\
	movq	%rsp, %rbp						;\
	pushq	%rbx							;\
	pushq	%r12							;\
	pushq	%r13							;\
	pushq	%r14							;\
	pushq	%r15							;\
	pushq	%rdx		/* the status pointer of receive */	;\
	SETARGS								;\
	movl	$VEC, %edi						;\
	syscall			/* trap to the kernel */		;\
	popq	%rdx							;\
	POSTTRAP							;\
	popq	%r15							;\
	popq	%r14							;\
	popq	%r13							;\
	popq	%r12							;\
	popq	%rbx							;\
	popq	%rbp							;\
	ret

/* send(endpoint, message): %rax, %rbx and the call in %esi. */
#define IPCARGS(opcode)							\
	movl	%edi, %eax						;\
	movq	%rsi, %rbx						;\
	movl	$opcode, %esi

/* senda(table, count) */
#define SENDA_ARGS							\
	movq	%rsi, %rax						;\
	movq	%rdi, %rbx						;\
	movl	$SENDA, %esi

/* do_kernel_call(message) */
#define KERNARGS							\
	movq	%rdi, %rax

/* waitaddr(mw) and addrkey(ak): the argument in %rbx, 0 in %rax. */
#define PTRARGS(opcode)							\
	xorl	%eax, %eax						;\
	movq	%rdi, %rbx						;\
	movl	$opcode, %esi

#define GETSTATUS							\
	movl	%ebx, (%rdx)

IPCFUNC(send,IPCARGS(SEND),IPCVEC_UM,)
IPCFUNC(receive,IPCARGS(RECEIVE),IPCVEC_UM,GETSTATUS)
IPCFUNC(sendrec,IPCARGS(SENDREC),IPCVEC_UM,)
IPCFUNC(sendnb,IPCARGS(SENDNB),IPCVEC_UM,)
IPCFUNC(replyrec,IPCARGS(REPLYREC),IPCVEC_UM,GETSTATUS)
IPCFUNC(notify,IPCARGS(NOTIFY),IPCVEC_UM,)
IPCFUNC(senda,SENDA_ARGS,IPCVEC_UM,)
IPCFUNC(park,IPCARGS(PARK),IPCVEC_UM,)
IPCFUNC(unpark,IPCARGS(UNPARK),IPCVEC_UM,)
IPCFUNC(pool_receive,IPCARGS(POOLRECV),IPCVEC_UM,GETSTATUS)
IPCFUNC(pool_sendnb,IPCARGS(POOLSENDNB),IPCVEC_UM,)
IPCFUNC(pool_replyrec,IPCARGS(POOLREPLYREC),IPCVEC_UM,GETSTATUS)
IPCFUNC(faultrec,IPCARGS(FAULTREC),IPCVEC_UM,GETSTATUS)
IPCFUNC(waitaddr,PTRARGS(WAITADDR),IPCVEC_UM,)
IPCFUNC(wakeaddr,IPCARGS(WAKEADDR),IPCVEC_UM,)
IPCFUNC(addrkey,PTRARGS(ADDRKEY),IPCVEC_UM,)
IPCFUNC(do_kernel_call,KERNARGS,KERVEC_UM,)

	.data
	.balign	8
LABEL(usermapped_offset)
	.quad	0
