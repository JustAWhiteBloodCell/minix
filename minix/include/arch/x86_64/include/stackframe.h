#ifndef STACK_FRAME_H
#define STACK_FRAME_H

#include <sys/types.h>

typedef unsigned long reg_t;	/* machine register */
typedef reg_t segdesc_t;

/*
 * Registers of a process, as the kernel saves them on entry. The kernel
 * entry code pushes the general registers; the CPU pushes the last five
 * fields. The order of the fields must agree with the entry code and with
 * sconst.h.
 */
struct stackframe_s {
	reg_t r15;		/* last item pushed by save */
	reg_t r14;
	reg_t r13;
	reg_t r12;
	reg_t r11;
	reg_t r10;
	reg_t r9;
	reg_t r8;
	reg_t di;
	reg_t si;
	reg_t fp;		/* rbp */
	reg_t bx;
	reg_t dx;
	reg_t cx;
	reg_t retreg;		/* rax */
	reg_t pc;		/* rip: first item pushed by the CPU */
	reg_t cs;
	reg_t psw;		/* rflags */
	reg_t sp;
	reg_t ss;
};

#endif /* #ifndef STACK_FRAME_H */
