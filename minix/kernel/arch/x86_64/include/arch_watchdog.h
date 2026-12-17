#ifndef __X86_64_WATCHDOG_H__
#define __X86_64_WATCHDOG_H__

#include "kernel/kernel.h"

/*
 * The registers that the NMI entry (mpx.S) saves on the NMI stack: the
 * general registers in the order of PUSH_ALL (sconst.h), then the frame
 * of the CPU.
 */
struct nmi_frame {
	reg_t	r15;
	reg_t	r14;
	reg_t	r13;
	reg_t	r12;
	reg_t	r11;
	reg_t	r10;
	reg_t	r9;
	reg_t	r8;
	reg_t	rdi;
	reg_t	rsi;
	reg_t	rbp;
	reg_t	rbx;
	reg_t	rdx;
	reg_t	rcx;
	reg_t	rax;
	reg_t	pad;
	reg_t	pc;	/* arch independent name for program counter */
	reg_t	cs;
	reg_t	rflags;
	reg_t	rsp;
	reg_t	ss;
};

int x86_watchdog_start(void);

#define nmi_in_kernel(f)	((f)->cs == KERN_CS_SELECTOR)

#endif /* __X86_64_WATCHDOG_H__ */
