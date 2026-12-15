/* _cpuid() - interface to cpuid instruction */
/* void _cpuid(u32_t *eax, u32_t *ebx, u32_t *ecx, u32_t *edx); */
#include <machine/asm.h>

ENTRY(_cpuid)
	pushq	%rbx			/* rbx is callee-saved */
	movq	%rdx, %r8		/* r8 = ecx pointer */
	movq	%rcx, %r9		/* r9 = edx pointer */
	movq	%rsi, %r10		/* r10 = ebx pointer */
	movq	%rdi, %r11		/* r11 = eax pointer */
	movl	(%r11), %eax
	movl	(%r10), %ebx
	movl	(%r8), %ecx
	movl	(%r9), %edx
	cpuid
	movl	%eax, (%r11)
	movl	%ebx, (%r10)
	movl	%ecx, (%r8)
	movl	%edx, (%r9)
	popq	%rbx
	ret
