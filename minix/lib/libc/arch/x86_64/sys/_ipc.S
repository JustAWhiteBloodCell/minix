#include <minix/ipcconst.h>
#include <machine/asm.h>

/*
 * IPC through the interrupt gate. The registers have the same roles as on
 * i386: %rax holds the source or destination, %rbx the message pointer
 * and %rcx the call. On return, %rax holds the result and %rbx the
 * status. The C arguments come in %rdi, %rsi and %rdx. All routines keep
 * %rbx, which is callee-saved.
 */

ENTRY(_ipc_send_intr)
	pushq	%rbx
	movq	%rdi, %rax	/* rax = dest-src */
	movq	%rsi, %rbx	/* rbx = message pointer */
	movl	$SEND, %ecx	/* _ipc_send(dest, ptr) */
	int	$IPCVEC_INTR	/* trap to the kernel */
	popq	%rbx
	ret

ENTRY(_ipc_receive_intr)
	pushq	%rbx
	movq	%rdi, %rax	/* rax = dest-src */
	movq	%rsi, %rbx	/* rbx = message pointer */
	movl	$RECEIVE, %ecx	/* _ipc_receive(src, ptr, status) */
	int	$IPCVEC_INTR	/* trap to the kernel */
	movl	%ebx, (%rdx)	/* *status = rbx */
	popq	%rbx
	ret

ENTRY(_ipc_sendrec_intr)
	pushq	%rbx
	movq	%rdi, %rax	/* rax = dest-src */
	movq	%rsi, %rbx	/* rbx = message pointer */
	movl	$SENDREC, %ecx	/* _ipc_sendrec(srcdest, ptr) */
	int	$IPCVEC_INTR	/* trap to the kernel */
	popq	%rbx
	ret

ENTRY(_ipc_notify_intr)
	pushq	%rbx
	movq	%rdi, %rax	/* rax = destination */
	movl	$NOTIFY, %ecx	/* _ipc_notify(srcdst) */
	int	$IPCVEC_INTR	/* trap to the kernel */
	popq	%rbx
	ret

ENTRY(_ipc_sendnb_intr)
	pushq	%rbx
	movq	%rdi, %rax	/* rax = dest-src */
	movq	%rsi, %rbx	/* rbx = message pointer */
	movl	$SENDNB, %ecx	/* _ipc_sendnb(dest, ptr) */
	int	$IPCVEC_INTR	/* trap to the kernel */
	popq	%rbx
	ret

ENTRY(_ipc_replyrec_intr)
	pushq	%rbx
	movq	%rdi, %rax	/* rax = destination */
	movq	%rsi, %rbx	/* rbx = message pointer */
	movl	$REPLYREC, %ecx	/* _ipc_replyrec(dest, ptr, status) */
	int	$IPCVEC_INTR	/* trap to the kernel */
	movl	%ebx, (%rdx)	/* *status = rbx */
	popq	%rbx
	ret

ENTRY(_ipc_senda_intr)
	pushq	%rbx
	movq	%rsi, %rax	/* rax = count */
	movq	%rdi, %rbx	/* rbx = table */
	movl	$SENDA, %ecx	/* _ipc_senda(table, count) */
	int	$IPCVEC_INTR	/* trap to the kernel */
	popq	%rbx
	ret
