/* void *get_bp(void): return the frame pointer of the caller. */
#include <machine/asm.h>

ENTRY(get_bp)
	movq	%rbp, %rax
	ret
