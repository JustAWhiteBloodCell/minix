#include <minix/ipcconst.h>
#include <machine/asm.h>

/* int ipc_minix_kerninfo(struct minix_kerninfo **ki) */
ENTRY(ipc_minix_kerninfo)
	pushq	%rbx
	xorl	%eax, %eax
	xorl	%ebx, %ebx
	movl	$MINIX_KERNINFO, %ecx
	int	$IPCVEC_INTR	/* trap to the kernel */
	movq	%rbx, (%rdi)	/* *ki = rbx */
	popq	%rbx
	ret
