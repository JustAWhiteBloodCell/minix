#ifndef __SYS_VM_X86_64_H__
#define __SYS_VM_X86_64_H__

/*
 * Paging of x86_64 (long mode): four levels of tables with 512 entries of
 * 8 bytes. The names with the I386_ prefix are the bits that are the same
 * as on i386, so that the code that is common to the two architectures can
 * use them.
 */

/* An unsigned long constant, also in assembly code. */
#ifdef __ASSEMBLY__
#define _X86_64_UL(x)	x
#else
#define _X86_64_UL(x)	x##UL
#endif

#define I386_PAGE_SIZE		4096
#define X86_64_BIG_PAGE_SIZE	(2 * 1024 * 1024)	/* a PD entry with PS */

/* Page table entry bits. */
#define I386_VM_PRESENT	0x001	/* Page is present */
#define I386_VM_WRITE	0x002	/* Read/write access allowed */
#define I386_VM_READ	0x000	/* Read access only */
#define I386_VM_USER	0x004	/* User access allowed */
#define I386_VM_PWT	0x008	/* Write through */
#define I386_VM_PCD	0x010	/* Cache disable */
#define I386_VM_ACC	0x020	/* Accessed */
#define I386_VM_DIRTY    (1L<< 6)	/* Dirty */
#define I386_VM_PS	 (1L<< 7)	/* Page size (PD and PDPT entries) */
#define I386_VM_BIGPAGE	 I386_VM_PS
#define I386_VM_GLOBAL   (1L<< 8)	/* Global. */
#define I386_VM_PTAVAIL1 (1L<< 9)	/* Available for use. */
#define I386_VM_PTAVAIL2 (1L<<10)	/* Available for use. */
#define I386_VM_PTAVAIL3 (1L<<11)	/* Available for use. */
#define X86_64_VM_NX	 (_X86_64_UL(1)<<63)	/* No execute (with EFER.NXE) */

#define X86_64_VM_ADDR_MASK	_X86_64_UL(0x000FFFFFFFFFF000)	/* physical address */
#define X86_64_VM_PT_ENT_SIZE	8	/* Size of a page table entry */
#define X86_64_VM_PT_ENTRIES	512	/* Number of entries in a table */
#define X86_64_VM_LEVELS	4

/* The shift of the address bits that select an entry at each level. */
#define X86_64_VM_PML4_SHIFT	39
#define X86_64_VM_PDPT_SHIFT	30
#define X86_64_VM_PD_SHIFT	21
#define X86_64_VM_PT_SHIFT	12
#define X86_64_VM_INDEX(v, shift)	(((v) >> (shift)) & 0x1FF)

/*
 * The highest physical address of memory that MINIX uses. The kernel
 * ignores memory above it. The VM page bitmap has a bit for each page
 * below it, and each direct map maps all memory below it.
 */
#define X86_64_PHYS_MEM_MAX	(_X86_64_UL(64) << 30)	/* 64 GB */

/*
 * The kernel address space. All physical memory is mapped at the direct
 * map. The kernel image is linked in the top 2 GB (-mcmodel=kernel).
 * User space is the lower half.
 */
#define X86_64_DIRECT_MAP_BASE	_X86_64_UL(0xFFFF800000000000)
#define X86_64_KERNEL_BASE	_X86_64_UL(0xFFFFFFFF80000000)
#define X86_64_USER_TOP		_X86_64_UL(0x0000800000000000)

/*
 * The user address space. Programs use the addresses below
 * X86_64_USER_DATATOP (data, mmap and the stack). VM puts the pages that
 * the kernel maps into each process (the kernel information page, the
 * IPC routines) above it. VM has a direct map of all physical memory at
 * X86_64_VM_DMAP_BASE (entry 255 of the PML4) in its own page table only.
 */
#define X86_64_USER_DATATOP	_X86_64_UL(0x00007F0000000000)
#define X86_64_KERNMAP_BASE	_X86_64_UL(0x00007F4000000000)
#define X86_64_VM_DMAP_BASE	_X86_64_UL(0x00007F8000000000)

/* The System V ABI lets a function use 128 bytes below the stack pointer
 * (the red zone). The kernel must not write there, for example when it puts
 * a signal frame on the stack.
 */
#define X86_64_RED_ZONE		128

/* CR0 bits */
#define I386_CR0_PE		0x00000001	/* Protected mode  */
#define I386_CR0_MP		0x00000002	/* Monitor Coprocessor  */
#define I386_CR0_EM		0x00000004	/* Emulate  */
#define I386_CR0_TS		0x00000008	/* Task Switched  */
#define I386_CR0_ET		0x00000010	/* Extension Type  */
#define I386_CR0_NE		0x00000020	/* Numeric Error  */
#define I386_CR0_WP		0x00010000	/* Write protect */
#define I386_CR0_PG		0x80000000	/* Enable paging */

/* some CR4 bits */
#define I386_CR4_VME		0x00000001	/* Virtual 8086 */
#define I386_CR4_PVI		0x00000002	/* Virtual ints */
#define I386_CR4_TSD		0x00000004	/* RDTSC privileged */
#define I386_CR4_DE		0x00000008	/* Debugging extensions */
#define I386_CR4_PSE		0x00000010	/* Page size extensions */
#define I386_CR4_PAE		0x00000020	/* Physical addr extens. */
#define I386_CR4_MCE		0x00000040	/* Machine check enable */
#define I386_CR4_PGE		0x00000080	/* Global page flag enable */
#define I386_CR4_OSFXSR		0x00000200	/* FXSAVE and FXRSTOR */
#define I386_CR4_OSXMMEXCPT	0x00000400	/* SIMD exceptions */
#define I386_CR4_OSXSAVE	0x00040000	/* XSAVE and the XCR0 register */
#define I386_CR4_FSGSBASE	0x00010000	/* RDFSBASE, WRFSBASE, RDGSBASE, WRGSBASE */

/* Pagefault error code bits */
#define I386_VM_PFE_P	0x01	/* Pagefault caused by non-present page.
				 * (otherwise protection violation.)
				 */
#define I386_VM_PFE_W	0x02	/* Caused by write (otherwise read) */
#define I386_VM_PFE_U	0x04	/* CPU in user mode (otherwise supervisor) */
#define X86_64_VM_PFE_I	0x10	/* Caused by an instruction fetch */

#include <machine/cpuidflags.h>

#endif /* __SYS_VM_X86_64_H__ */
