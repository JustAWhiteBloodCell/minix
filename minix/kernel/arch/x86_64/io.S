/*
 * Port I/O and interrupt control for the kernel and the drivers:
 *	unsigned inb(u16_t port);	void outb(u16_t port, u8_t value);
 *	unsigned inw(u16_t port);	void outw(u16_t port, u16_t value);
 *	unsigned inl(u16_t port);	void outl(u16_t port, u32_t value);
 *	void intr_disable(void);	void intr_enable(void);
 */
#include <machine/asm.h>

ENTRY(inb)
	movl	%edi, %edx
	xorl	%eax, %eax
	inb	%dx
	ret

ENTRY(inw)
	movl	%edi, %edx
	xorl	%eax, %eax
	inw	%dx
	ret

ENTRY(inl)
	movl	%edi, %edx
	inl	%dx
	ret

ENTRY(outb)
	movl	%edi, %edx
	movl	%esi, %eax
	outb	%dx
	ret

ENTRY(outw)
	movl	%edi, %edx
	movl	%esi, %eax
	outw	%dx
	ret

ENTRY(outl)
	movl	%edi, %edx
	movl	%esi, %eax
	outl	%dx
	ret

ENTRY(intr_disable)
	cli
	ret

ENTRY(intr_enable)
	sti
	ret
