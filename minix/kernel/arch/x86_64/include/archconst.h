#ifndef _X86_64_ACONST_H
#define _X86_64_ACONST_H 1

#include <machine/interrupt.h>
#include <machine/memory.h>

/* Constants for long mode. */

/* Table sizes. */
#define IDT_SIZE 256	/* the table has all vectors */

/*
 * GDT layout. SYSCALL loads CS from STAR[47:32] and SS from that value
 * plus 8. SYSRETQ loads CS from STAR[63:48] plus 16 and SS from STAR[63:48]
 * plus 8. Thus the order is: kernel code, kernel data, a 32-bit user code
 * slot (not used), user data, user code.
 *
 * A TSS descriptor has 16 bytes in long mode: it uses two GDT slots.
 */
#define KERN_CS_INDEX        1
#define KERN_DS_INDEX        2
#define USER_CS32_INDEX      3
#define USER_DS_INDEX        4
#define USER_CS_INDEX        5
#define TSS_INDEX_FIRST      6
#define TSS_INDEX(cpu)       (TSS_INDEX_FIRST + 2 * (cpu)) /* per cpu tss */
#define GDT_SIZE             (TSS_INDEX(CONFIG_MAX_CPUS))

#define SEG_SELECTOR(i)          ((i)*8)
#define KERN_CS_SELECTOR SEG_SELECTOR(KERN_CS_INDEX)
#define KERN_DS_SELECTOR SEG_SELECTOR(KERN_DS_INDEX)
#define USER_CS32_SELECTOR (SEG_SELECTOR(USER_CS32_INDEX) | USER_PRIVILEGE)
#define USER_CS_SELECTOR (SEG_SELECTOR(USER_CS_INDEX) | USER_PRIVILEGE)
#define USER_DS_SELECTOR (SEG_SELECTOR(USER_DS_INDEX) | USER_PRIVILEGE)
#define TSS_SELECTOR(cpu)	SEG_SELECTOR(TSS_INDEX(cpu))

#define DESC_SIZE	8

/* Privileges. */
#define INTR_PRIVILEGE       0	/* kernel and interrupt handlers */
#define USER_PRIVILEGE       3	/* servers and user processes */
#define RPL_MASK             0x03	/* bits in selector RPL */

/* Exception vector numbers. */
#define BOUNDS_VECTOR        5	/* bounds check failed */
#define INVAL_OP_VECTOR      6	/* invalid opcode */
#define COPROC_NOT_VECTOR    7	/* coprocessor not available */
#define DOUBLE_FAULT_VECTOR  8
#define COPROC_SEG_VECTOR    9	/* coprocessor segment overrun */
#define INVAL_TSS_VECTOR    10	/* invalid TSS */
#define SEG_NOT_VECTOR      11	/* segment not present */
#define STACK_FAULT_VECTOR  12	/* stack exception */
#define PROTECTION_VECTOR   13	/* general protection */
#define PAGE_FAULT_VECTOR   14
#define COPROC_ERR_VECTOR   16	/* coprocessor error */
#define ALIGNMENT_CHECK_VECTOR	17
#define MACHINE_CHECK_VECTOR	18
#define SIMD_EXCEPTION_VECTOR	19     /* SIMD Floating-Point Exception (#XM) */

/* Selector bits. */
#define TI                0x04	/* table indicator */
#define RPL               0x03	/* requester privilege level */

/* Access-byte and type-byte bits. */
#define PRESENT           0x80	/* set for descriptor present */
#define DPL               0x60	/* descriptor privilege level mask */
#define DPL_SHIFT            5
#define SEGMENT           0x10	/* set for segment-type descriptors */
#define EXECUTABLE        0x08	/* set for executable segment */
#define READABLE          0x02	/* set for readable segment if executable */
#define WRITEABLE         0x02	/* set for writeable segment if !executable */
#define ACCESSED          0x01	/* set if segment accessed */

/* Granularity byte. */
#define GRANULAR	  0x80	/* set for 4K granularity */
#define DEFAULT		  0x40	/* set for 32-bit defaults (executable seg) */
#define LONG_MODE	  0x20	/* set for a 64-bit code segment */
#define LIMIT_HIGH	  0x0F	/* mask for high bits of limit */

/* System descriptor types in long mode. */
#define TSS_TYPE	   0x9	/* available 64-bit TSS */
#define INT_GATE_TYPE	   0xE	/* 64-bit interrupt gate */

/* Program status word (RFLAGS). */
#define INIT_PSW      0x0200    /* initial psw */
#define INIT_TASK_PSW 0x1200    /* initial psw for tasks (with IOPL 1) */
#define TRACEBIT      0x0100    /* OR this with psw in proc[] for tracing */
#define SETPSW(rp, new)         /* permits only certain bits to be set */ \
        ((rp)->p_reg.psw = ((rp)->p_reg.psw & ~0xCD5) | ((new) & 0xCD5))
#define IF_MASK 0x00000200
#define IOPL_MASK 0x003000

#define INTEL_CPUID_GEN_EBX	0x756e6547 /* ASCII value of "Genu" */
#define INTEL_CPUID_GEN_EDX	0x49656e69 /* ASCII value of "ineI" */
#define INTEL_CPUID_GEN_ECX	0x6c65746e /* ASCII value of "ntel" */

#define AMD_CPUID_GEN_EBX	0x68747541 /* ASCII value of "Auth" */
#define AMD_CPUID_GEN_EDX	0x69746e65 /* ASCII value of "enti" */
#define AMD_CPUID_GEN_ECX	0x444d4163 /* ASCII value of "cAMD" */

#define CPU_VENDOR_INTEL	0
#define CPU_VENDOR_AMD		2
#define CPU_VENDOR_UNKNOWN	0xff

/*
 * The FPU state of a process: the image of FXSAVE (512 bytes), or of XSAVE
 * with the x87, SSE and AVX parts (832 bytes). XSAVE needs 64-byte aligned
 * memory.
 */
#define FPUALIGN		64
#define FPU_AREA_SIZE		1024

/*
 * The number of bytes at the top of the kernel stack for the pointer to the
 * current process and the cpu id (two words). The value keeps the stack
 * aligned to 16 bytes.
 */
#define X86_STACK_TOP_RESERVED	16

#define PG_ALLOCATEME ((phys_bytes)-1)

/* MSRs */
#define INTEL_MSR_PERFMON_CRT0         0xc1
#define INTEL_MSR_PERFMON_SEL0        0x186

#define INTEL_MSR_PERFMON_SEL0_ENABLE (1 << 22)

#define AMD_EFER_SCE		(1L << 0) /* SYSCALL/SYSRET enabled */
#define AMD_EFER_NXE		(1L << 11) /* no-execute pages enabled */
#define IA32_MSR_PAT		0x277		/* page attribute table */
/* The page attribute table: entry 1 (PWT without PCD) is write-combining
 * (1); the other entries have their values after a reset: write-back (6),
 * uncached minus (7), uncached (0) and write-through (4).
 */
#define IA32_PAT_LO		0x00070106	/* entries 0 to 3 */
#define IA32_PAT_HI		0x00070406	/* entries 4 to 7 */
#define AMD_MSR_EFER		0xC0000080	/* extended features msr */
#define AMD_MSR_STAR		0xC0000081	/* SYSCALL segments */
#define AMD_MSR_LSTAR		0xC0000082	/* SYSCALL entry, 64-bit mode */
#define AMD_MSR_FMASK		0xC0000084	/* SYSCALL RFLAGS mask */
#define AMD_MSR_FS_BASE		0xC0000100	/* base of %fs (TLS) */
#define AMD_MSR_GS_BASE		0xC0000101	/* base of %gs */
#define AMD_MSR_KERNEL_GS_BASE	0xC0000102	/* base that swapgs loads */

/* trap styles recorded on kernel entry and exit */
#define KTS_NONE	1 /* invalid */
#define KTS_INT_HARD	2 /* exception / hard interrupt */
#define KTS_INT_ORIG	3 /* soft interrupt from libc */
#define KTS_INT_UM	4 /* soft interrupt from usermapped code */
#define KTS_FULLCONTEXT	5 /* must restore full context */
#define KTS_SYSCALL	7 /* SYSCALL instruction (usermapped) */

#endif /* _X86_64_ACONST_H */
