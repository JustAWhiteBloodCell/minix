#include <minix/ipcconst.h>
#include <machine/asm.h>

/* int _do_kernel_call_intr(message *m): the kernel finds m in %rax. */
ENTRY(_do_kernel_call_intr)
	movq	%rdi, %rax
	int	$KERVEC_INTR
	ret
