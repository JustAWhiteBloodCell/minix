
#ifndef _VM_H
#define _VM_H 1

/* Pseudo error codes */
#define VMSUSPEND       (-996)
#define EFAULT_SRC	(-995)
#define EFAULT_DST	(-994)

#define PHYS_COPY_CATCH(src, dst, size, a) {	\
	get_cpulocal_var(catch_pagefaults)++;	\
	a = phys_copy(src, dst, size);		\
	get_cpulocal_var(catch_pagefaults)--;	\
	}

/*
 * Print a message about a copy that fails. In shared mode of the big kernel
 * lock, print nothing: the kernel does the call again in exclusive mode
 * (kernel_call_shared()), and then prints the message.
 */
#define copy_warn(...) do {			\
	if (!bkl_is_shared())			\
		printf(__VA_ARGS__);		\
	} while (0)

#endif


