/* int getprocessor(void): return 586, 686, ... from the CPUID family. */
/* All x86_64 processors have CPUID. */
#include <machine/asm.h>

ENTRY(getprocessor)
	pushq	%rbx			/* cpuid changes rbx */
	movl	$1, %eax
	cpuid
	andb	$0x0F, %ah		/* Extract the family (5, 6, ...) */
	movzbl	%ah, %eax
	cmpl	$15, %eax		/* 15: extended family */
	jne	1f
	movl	$6, %eax		/* Make it 686 */
1:	imull	$100, %eax		/* 500, 600, ... */
	addl	$86, %eax		/* 586, 686, ... */
	popq	%rbx
	ret
