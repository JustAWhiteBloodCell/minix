/*
 * The start code of an application processor (AP) on x86_64.
 *
 * The BSP copies this code to a page below 1 MB (copy_trampoline() in
 * arch_smp.c) and starts the AP there with the startup IPI. The AP starts
 * in real mode with %cs:%ip = base:0. The code:
 *  1. loads its own small GDT and goes to 32-bit protected mode;
 *  2. loads the boot page table of head.S (__ap_pt), enables long mode and
 *     paging, and goes to 64-bit mode;
 *  3. jumps to startup_ap_64 (mpx.S) in the top 2 GB.
 *
 * The boot page table maps the first 4 GB of physical memory 1:1, thus
 * the code below 1 MB stays mapped when paging starts. The code does not
 * know its address when it is linked: it computes the address from %cs and
 * keeps it in %ebx.
 */

#include <machine/asm.h>
#include <machine/vm.h>
#include "archconst.h"

#define TRAMP(sym)	((sym) - _C_LABEL(trampoline))

#define TR_CS32		0x08	/* the selectors of the GDT below */
#define TR_DS32		0x10
#define TR_CS64		0x18

#define CR0_PE		0x00000001
#define CR0_PG_PE_WP	0x80010001
#define CR4_PAE		0x00000020
#define EFER_LME	0x00000100

	.text
	.balign	4096
	.code16
ENTRY(trampoline)
	cli
	cld

	/* The data is in the code segment. %ebx: the base address. */
	movw	%cs, %ax
	movw	%ax, %ds
	xorl	%ebx, %ebx
	movw	%ax, %bx
	shll	$4, %ebx

	/* Put the linear addresses into the GDT pointer and the jumps. */
	leal	TRAMP(tr_gdt)(%ebx), %eax
	movl	%eax, TRAMP(tr_gdt_desc) + 2
	leal	TRAMP(tr_prot32)(%ebx), %eax
	movl	%eax, TRAMP(tr_jmp32)
	leal	TRAMP(tr_long64)(%ebx), %eax
	movl	%eax, TRAMP(tr_jmp64)

	/* Go to 32-bit protected mode. */
	lgdtl	TRAMP(tr_gdt_desc)
	movl	%cr0, %eax
	orl	$CR0_PE, %eax
	movl	%eax, %cr0
	ljmpl	*TRAMP(tr_jmp32)

	.code32
tr_prot32:
	movl	$TR_DS32, %eax
	movl	%eax, %ds
	movl	%eax, %es
	movl	%eax, %ss

	/* Enable PAE, load the boot page table, enable long mode and paging. */
	movl	%cr4, %eax
	orl	$CR4_PAE, %eax
	movl	%eax, %cr4
	movl	TRAMP(__ap_pt)(%ebx), %eax
	movl	%eax, %cr3
	movl	$AMD_MSR_EFER, %ecx
	rdmsr
	orl	$EFER_LME, %eax
	wrmsr
	movl	%cr0, %eax
	orl	$CR0_PG_PE_WP, %eax
	movl	%eax, %cr0

	/* Go to 64-bit mode. */
	ljmpl	*TRAMP(tr_jmp64)(%ebx)

	.code64
tr_long64:
	/* Go to the kernel in the top 2 GB. */
	movabsq	$_C_LABEL(startup_ap_64), %rax
	jmp	*%rax

	.balign	8
tr_gdt:
	.quad	0			/* null */
	.quad	0x00cf9a000000ffff	/* TR_CS32: 32-bit code */
	.quad	0x00cf92000000ffff	/* TR_DS32: data */
	.quad	0x00af9a000000ffff	/* TR_CS64: 64-bit code */
tr_gdt_desc:
	.word	4 * 8 - 1
	.long	0			/* the linear address of tr_gdt */

	.balign	4
tr_jmp32:				/* far pointer: offset, selector */
	.long	0
	.word	TR_CS32
	.balign	4
tr_jmp64:
	.long	0
	.word	TR_CS64

	.balign	4
LABEL(__ap_id)				/* the cpu id of the AP */
	.long	0
LABEL(__ap_pt)				/* the physical address of the PML4 */
	.long	0
LABEL(__trampoline_end)
