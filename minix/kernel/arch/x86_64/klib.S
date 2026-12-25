/*
 * Assembly utility routines of the kernel for x86_64. The arguments come in
 * %rdi, %rsi, %rdx and %rcx (System V ABI).
 */

#include <minix/config.h>
#include <minix/const.h>
#include <minix/ipcconst.h>
#include <machine/asm.h>
#include <machine/interrupt.h>
#include <machine/vm.h>
#include "archconst.h"
#include "kernel/const.h"
#include "sconst.h"

	.text

ENTRY(__main)
	ret

/*
 * void phys_insw(u16_t port, vir_bytes buf, size_t count);
 * void phys_insb(u16_t port, vir_bytes buf, size_t count);
 * void phys_outsw(u16_t port, vir_bytes buf, size_t count);
 * void phys_outsb(u16_t port, vir_bytes buf, size_t count);
 * Transfer an array between an I/O port and memory. The count is in bytes.
 * buf is a virtual address in the current address space: do_sdevio
 * switches to the address space of the process that owns the buffer.
 */
ENTRY(phys_insw)
	movq	%rdx, %rcx
	shrq	$1, %rcx
	movl	%edi, %edx
	movq	%rsi, %rdi
	cld
	rep	insw
	ret

ENTRY(phys_insb)
	movq	%rdx, %rcx
	movl	%edi, %edx
	movq	%rsi, %rdi
	cld
	rep	insb
	ret

ENTRY(phys_outsw)
	movq	%rdx, %rcx
	shrq	$1, %rcx
	movl	%edi, %edx
	cld
	rep	outsw
	ret

ENTRY(phys_outsb)
	movq	%rdx, %rcx
	movl	%edi, %edx
	cld
	rep	outsb
	ret

/*
 * phys_bytes phys_copy(vir_bytes source, vir_bytes destination,
 *	size_t bytecount);
 * Copy a block of memory between two kernel addresses. The result is 0, or
 * the fault address if the exception handler sends the copy to
 * phys_copy_fault_in_kernel.
 */
ENTRY(phys_copy)
	movq	%rdx, %rcx
	xchgq	%rdi, %rsi	/* movs copies from %rsi to %rdi */
	cld
	cmpq	$16, %rcx	/* avoid the align overhead for small counts */
	jb	1f
	movq	%rsi, %rcx	/* align the source to 8 bytes */
	negq	%rcx
	andq	$7, %rcx
	subq	%rcx, %rdx
	rep	movsb
	movq	%rdx, %rcx
	shrq	$3, %rcx
	rep	movsq
	movq	%rdx, %rcx
	andq	$7, %rcx
1:	rep	movsb
	xorl	%eax, %eax
LABEL(phys_copy_fault)		/* kernel can send us here */
	ret

LABEL(phys_copy_fault_in_kernel)	/* kernel can send us here */
	movq	%cr2, %rax
	ret

/*
 * int copy_msg_from_user(message * user_mbuf, message * dst);
 *
 * Copy a message from user space to a kernel buffer. The address space of
 * the process must be loaded (cr3). The copy does not change m_source of the
 * destination: the kernel sets it.
 *
 * If the user pointer is not valid, the copy causes an exception. The
 * exception handler sends the execution to __user_copy_msg_pointer_failure,
 * which returns -1.
 */
ENTRY(copy_msg_from_user)
	movl	4(%rdi), %eax		/* m_type */
	movl	%eax, 4(%rsi)
	movq	$1, %rcx
1:	movq	(%rdi,%rcx,8), %rax	/* the payload */
	movq	%rax, (%rsi,%rcx,8)
	incq	%rcx
	cmpq	$(8 + MSG_PAYLOAD_SIZE) / 8, %rcx
	jne	1b
LABEL(__copy_msg_from_user_end)
	xorl	%eax, %eax
	ret

/*
 * int copy_msg_to_user(message * src, message * user_mbuf);
 *
 * Copy a message from a kernel buffer to user space.
 */
ENTRY(copy_msg_to_user)
	xorq	%rcx, %rcx
1:	movq	(%rdi,%rcx,8), %rax
	movq	%rax, (%rsi,%rcx,8)
	incq	%rcx
	cmpq	$(8 + MSG_PAYLOAD_SIZE) / 8, %rcx
	jne	1b
LABEL(__copy_msg_to_user_end)
	xorl	%eax, %eax
	ret

ENTRY(__user_copy_msg_pointer_failure)
	movl	$-1, %eax
	ret

/*
 * vir_bytes phys_memset(vir_bytes dst, u32_t pattern, size_t bytecount);
 * Fill a block of memory with a 32-bit pattern.
 */
ENTRY(phys_memset)
	movq	%rdx, %r8
	movl	%esi, %eax
	movq	%rdx, %rcx
	shrq	$2, %rcx
	cld
	rep	stosl
	movq	%r8, %rcx
	andq	$3, %rcx
	rep	stosb
LABEL(memset_fault)		/* kernel can send us here */
	xorl	%eax, %eax
	ret

LABEL(memset_fault_in_kernel)	/* kernel can send us here */
	movq	%cr2, %rax
	ret

/*
 * void x86_triplefault(void);
 * Reset the system: load an empty IDT and cause an exception.
 */
ENTRY(x86_triplefault)
	lidt	idt_zero(%rip)
	int	$3	/* anything goes, the CPU will not like it */

/*
 * void halt_cpu(void);
 * Enable interrupts and halt the CPU until an interrupt comes. Return with
 * interrupts disabled. The interrupt handlers return with interrupts
 * disabled (see IDLE_INT_RETURN_FIXUP in sconst.h). The CPU can also
 * continue after hlt with no interrupt, for example after a system
 * management interrupt or in a virtual machine: the cli covers that case.
 */
ENTRY(halt_cpu)
	sti
.globl _C_LABEL(halt_cpu_hlt)
_C_LABEL(halt_cpu_hlt):
	hlt /* interrupts enabled only after this instruction is executed! */
	cli
	ret

/*
 * void poweroff_vmware_clihlt(void);
 * VMware stops the virtual machine on this sequence when the parameter
 * gui.exitOnCLIHLT is set to TRUE.
 */
ENTRY(poweroff_vmware_clihlt)
	pushq	%rbx
	movl	$1, %eax
	cpuid
	testl	$(1<<31), %ecx	/* "virtualized" */
	jz	1f
	movl	$0x40000000, %eax	/* the hypervisor leaf */
	cpuid
	cmpl	$0x61774D56, %ebx	/* ASCII "VMwa" */
	jne	1f
	cmpl	$0x4D566572, %ecx	/* ASCII "reVM" */
	jne	1f
	cmpl	$0x65726177, %edx	/* ASCII "ware" */
	jne	1f
	cli
	hlt
1:	popq	%rbx
	ret

ENTRY(read_cpu_flags)
	pushfq
	popq	%rax
	ret

ENTRY(read_ds)
	xorl	%eax, %eax
	movw	%ds, %ax
	ret

ENTRY(read_cs)
	xorl	%eax, %eax
	movw	%cs, %ax
	ret

ENTRY(read_ss)
	xorl	%eax, %eax
	movw	%ss, %ax
	ret

/* FPU */
ENTRY(fninit)
	fninit
	ret

ENTRY(clts)
	clts
	ret

ENTRY(fnstsw)
	xorl	%eax, %eax
	fnstsw	%ax
	ret

ENTRY(fnstcw)
	fnstcw	(%rdi)
	ret

ENTRY(fxsave)
	.byte	0x48		/* REX.W: the 64-bit format */
	fxsave	(%rdi)
	ret

/* Save all parts of the FPU state that XCR0 turns on. */
ENTRY(xsave)
	movl	$-1, %eax
	movl	$-1, %edx
	xsave64	(%rdi)
	ret

/*
 * fxrstor and xrstor are between fxrstor and __fxrstor_end: the exception
 * handler sends a restore that fails to __frstor_failure.
 */
ENTRY(fxrstor)
	.byte	0x48		/* REX.W: the 64-bit format */
	fxrstor	(%rdi)
	jmp	1f
ENTRY(xrstor)
	movl	$-1, %eax
	movl	$-1, %edx
	xrstor64 (%rdi)
1:
ENTRY(__fxrstor_end)
	xorl	%eax, %eax
	ret

/* The exception handler sends a failed fxrstor here. */
ENTRY(__frstor_failure)
	movl	$1, %eax
	ret

/* Control registers */
ENTRY(read_cr0)
	movq	%cr0, %rax
	ret
ENTRY(read_cr2)
	movq	%cr2, %rax
	ret
ENTRY(read_cr3)
	movq	%cr3, %rax
	ret
ENTRY(read_cr4)
	movq	%cr4, %rax
	ret
ENTRY(write_cr0)
	movq	%rdi, %cr0
	ret
ENTRY(write_cr3)
	movq	%rdi, %cr3
	ret
ENTRY(write_cr4)
	movq	%rdi, %cr4
	ret

ENTRY(reload_cr3)
ENTRY(refresh_tlb)
	movq	%cr3, %rax
	movq	%rax, %cr3
	ret

/* Descriptor tables */
ENTRY(x86_ltr)
	ltr	%di
	ret
ENTRY(x86_lidt)
	lidt	(%rdi)
	ret
ENTRY(x86_lgdt)
	lgdt	(%rdi)
	ret
ENTRY(x86_sgdt)
	sgdt	(%rdi)
	ret
ENTRY(x86_sidt)
	sidt	(%rdi)
	ret

/* Segment registers */
ENTRY(x86_load_ds)
	movw	%di, %ds
	ret
ENTRY(x86_load_es)
	movw	%di, %es
	ret
ENTRY(x86_load_fs)
	movw	%di, %fs
	ret
ENTRY(x86_load_gs)
	movw	%di, %gs
	ret
ENTRY(x86_load_ss)
	movw	%di, %ss
	ret

/* Load the kernel code segment with a far return. */
ENTRY(x86_load_kerncs)
	popq	%rax
	pushq	$KERN_CS_SELECTOR
	pushq	%rax
	lretq

ENTRY(i386_invlpg)
	invlpg	(%rdi)
	ret

/*
 * void ia32_msr_read(u32_t reg, u32_t * hi, u32_t * lo);
 * void ia32_msr_write(u32_t reg, u32_t hi, u32_t lo);
 */
ENTRY(ia32_msr_read)
	movq	%rdx, %r8
	movl	%edi, %ecx
	rdmsr
	movl	%edx, (%rsi)
	movl	%eax, (%r8)
	ret

ENTRY(ia32_msr_write)
	movl	%edi, %ecx
	movl	%edx, %eax
	movl	%esi, %edx
	wrmsr
	ret

/*
 * void __switch_address_space(struct proc *p, struct proc ** ptproc);
 *
 * Load %cr3 with the page table of p, if it is not already loaded: a load
 * flushes the TLB. ptproc becomes p also if %cr3 does not change, because
 * the threads of a process share one page table: the thread that loaded
 * %cr3 can exit while another thread runs.
 */
ENTRY(__switch_address_space)
	movq	P_CR3(%rdi), %rax
	testq	%rax, %rax
	je	0f
	movq	%cr3, %rcx
	cmpq	%rcx, %rax
	je	1f
	movq	%rax, %cr3
1:	movq	%rdi, (%rsi)
0:	ret

/* acknowledge just the master PIC */
ENTRY(eoi_8259_master)
	movb	$END_OF_INT, %al
	outb	$INT_CTL
	ret

/* we have to acknowledge both PICs */
ENTRY(eoi_8259_slave)
	movb	$END_OF_INT, %al
	outb	$INT_CTL
	outb	$INT2_CTL
	ret

#ifdef CONFIG_SMP
/*
 * void arch_spinlock_lock(atomic_t *lock);
 * Set the lock word (32 bits) to 1. If it was 1, read the word with pause
 * instructions until it is 0, then try again. The read does not lock the
 * bus, and the CPU tries again as soon as the lock is free. The exchange is
 * also a full memory barrier.
 */
ENTRY(arch_spinlock_lock)
2:	movl	$1, %ecx
	xchgl	%ecx, (%rdi)
	testl	%ecx, %ecx
	je	0f
3:	pause
	cmpl	$0, (%rdi)
	jne	3b
	jmp	2b
0:	ret

/*
 * void arch_spinlock_unlock(atomic_t *lock);
 * The CPU does its stores in order, thus the next owner of the lock sees all
 * changes of this owner. No fence is necessary.
 */
ENTRY(arch_spinlock_unlock)
	movl	$0, (%rdi)
	ret
#endif /* CONFIG_SMP */

ENTRY(mfence)
	mfence
	ret

ENTRY(arch_pause)
	pause
	ret

ENTRY(read_ebp)
	movq	%rbp, %rax
	ret

ENTRY(interrupts_enable)
	sti
	ret

ENTRY(interrupts_disable)
	cli
	ret

/*
 * void switch_k_stack(void * esp, void (* continuation)(void));
 *
 * Set the stack pointer to the given value and continue at the given
 * address.
 */
ENTRY(switch_k_stack)
	xorl	%ebp, %ebp	/* the end of the stack trace */
	movq	%rdi, %rsp
	jmp	*%rsi

	.data
	.balign 8
idt_zero:
	.word	0
	.quad	0
