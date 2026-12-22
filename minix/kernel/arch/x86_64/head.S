/*
 * The entry of the kernel. The boot loader starts the kernel in 32-bit
 * protected mode without paging (multiboot). This code makes the boot page
 * table, enables long mode and jumps to the kernel in the top 2 GB.
 *
 * The boot page table maps:
 *  - the first 4 GB of physical memory 1:1, for this code only;
 *  - the first 4 GB at the direct map (X86_64_DIRECT_MAP_BASE);
 *  - the first 1 GB at the kernel base (X86_64_KERNEL_BASE).
 * All mappings use pages of 2 MB. pg_utils.c later makes the final page
 * table.
 */

#include "kernel/kernel.h"
#include <machine/vm.h>
#include <machine/asm.h>
#include <machine/multiboot.h>
#include "multiboot2.h"
#include "archconst.h"
#include "arch_proto.h"

/* Physical address of a symbol in the kernel part of the image. */
#define PHYS(sym)	((sym) - X86_64_KERNEL_BASE)

#define PTE_TABLE	(I386_VM_PRESENT | I386_VM_WRITE)
#define PTE_BIG		(I386_VM_PRESENT | I386_VM_WRITE | I386_VM_PS)

#define CR4_PAE		0x20
#define EFER_LME	0x100
#define CR0_PG_PE_WP	0x80010001

	.section .boot, "ax"
	.code32
	.globl	MINIX
MINIX:
	jmp	multiboot_init

	.balign 8

#define MULTIBOOT_FLAGS (MULTIBOOT_HEADER_WANT_MEMORY | MULTIBOOT_HEADER_MODS_ALIGNED)

multiboot_magic:
	.long MULTIBOOT_HEADER_MAGIC
multiboot_flags:
	.long MULTIBOOT_FLAGS
multiboot_checksum:
	.long -(MULTIBOOT_HEADER_MAGIC + MULTIBOOT_FLAGS)
	.long 0
	.long 0
	.long 0
	.long 0
	.long 0
/* Video mode */
multiboot_mode_type:
	.long MULTIBOOT_VIDEO_MODE_EGA
multiboot_width:
	.long MULTIBOOT_CONSOLE_COLS
multiboot_height:
	.long MULTIBOOT_CONSOLE_LINES
multiboot_depth:
	.long 0

/*
 * The header for Multiboot2, for a computer with UEFI. The loader selects a
 * graphics mode with 32 bits for each pixel, if there is one: UEFI has no
 * text mode.
 */
	.balign 8
multiboot2_header:
	.long MULTIBOOT2_HEADER_MAGIC
	.long MULTIBOOT2_ARCH_I386
	.long multiboot2_header_end - multiboot2_header
	.long -(MULTIBOOT2_HEADER_MAGIC + MULTIBOOT2_ARCH_I386 + (multiboot2_header_end - multiboot2_header))
	.balign 8
	.short MULTIBOOT2_HEADER_TAG_ALIGN
	.short 0
	.long 8
	.balign 8
	.short MULTIBOOT2_HEADER_TAG_FB
	.short MULTIBOOT2_HEADER_OPTIONAL
	.long 20
	.long 0			/* no preferred width and height */
	.long 0
	.long 32
	.balign 8
	.short MULTIBOOT2_HEADER_TAG_END
	.short 0
	.long 8
multiboot2_header_end:

multiboot_init:
	cli
	cld
	/* Keep the multiboot magic and information pointer. */
	movl	%eax, %edi
	movl	%ebx, %esi

	/* Four page directories map the first 4 GB with 2 MB pages. */
	movl	$PHYS(boot_pd), %ebx
	xorl	%ecx, %ecx
1:	movl	%ecx, %eax
	shll	$21, %eax
	orl	$PTE_BIG, %eax
	movl	%eax, (%ebx,%ecx,8)
	movl	%ecx, %eax
	shrl	$11, %eax		/* bits 32 and up of the address */
	movl	%eax, 4(%ebx,%ecx,8)
	incl	%ecx
	cmpl	$(4 * 512), %ecx
	jne	1b

	/* The PDPT of the low half and of the direct map: 4 x 1 GB. */
	movl	$PHYS(boot_pdpt_low), %ebx
	movl	$(PHYS(boot_pd) + PTE_TABLE), %eax
	xorl	%ecx, %ecx
2:	movl	%eax, (%ebx,%ecx,8)
	addl	$I386_PAGE_SIZE, %eax
	incl	%ecx
	cmpl	$4, %ecx
	jne	2b

	/* The PDPT of the kernel: entry 510 maps the first 1 GB. */
	movl	$(PHYS(boot_pd) + PTE_TABLE), %eax
	movl	%eax, PHYS(boot_pdpt_kern) + 510 * 8

	/* PML4: entry 0 (1:1), 256 (direct map), 511 (kernel). */
	movl	$(PHYS(boot_pdpt_low) + PTE_TABLE), %eax
	movl	%eax, PHYS(boot_pml4)
	movl	%eax, PHYS(boot_pml4) + 256 * 8
	movl	$(PHYS(boot_pdpt_kern) + PTE_TABLE), %eax
	movl	%eax, PHYS(boot_pml4) + 511 * 8

	/* Enable PAE, load the page table, enable long mode and paging. */
	movl	%cr4, %eax
	orl	$CR4_PAE, %eax
	movl	%eax, %cr4
	movl	$PHYS(boot_pml4), %eax
	movl	%eax, %cr3
	movl	$AMD_MSR_EFER, %ecx
	rdmsr
	orl	$EFER_LME, %eax
	wrmsr
	movl	%cr0, %eax
	orl	$CR0_PG_PE_WP, %eax
	movl	%eax, %cr0

	/* Load a GDT with a 64-bit code segment and jump to it. */
	lgdt	boot_gdt_desc
	ljmp	$KERN_CS_SELECTOR, $start64

	.code64
start64:
	movl	$KERN_DS_SELECTOR, %eax
	movl	%eax, %ds
	movl	%eax, %es
	movl	%eax, %ss
	xorl	%eax, %eax
	movl	%eax, %fs
	movl	%eax, %gs
	movabsq	$high64, %rax
	jmp	*%rax

	.balign 8
boot_gdt:
	.quad	0			/* null */
	.quad	0x00af9a000000ffff	/* KERN_CS: 64-bit code, ring 0 */
	.quad	0x00cf92000000ffff	/* KERN_DS: data, ring 0 */
boot_gdt_desc:
	.word	3 * 8 - 1
	.long	boot_gdt

	.text
high64:
	/* Now in the top 2 GB. Use the boot stack. */
	movabsq	$k_initial_stktop, %rsp
	xorl	%ebp, %ebp
	pushq	$0
	popfq

	/* pre_init(magic, multiboot information) */
	movl	%edi, %edi
	movl	%esi, %esi
	call	_C_LABEL(pre_init)

	/* kmain(kinfo) on the kernel stack. */
	movabsq	$k_initial_stktop, %rsp
	movq	%rax, %rdi
	call	_C_LABEL(kmain)
0:	hlt
	jmp	0b

	.bss
	.balign	I386_PAGE_SIZE
	.globl	boot_pml4	/* the application processors also use it */
boot_pml4:
	.space	I386_PAGE_SIZE
boot_pdpt_low:
	.space	I386_PAGE_SIZE
boot_pdpt_kern:
	.space	I386_PAGE_SIZE
boot_pd:
	.space	4 * I386_PAGE_SIZE
