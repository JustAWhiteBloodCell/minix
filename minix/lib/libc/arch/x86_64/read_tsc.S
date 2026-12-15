#include <machine/asm.h>

/* void read_tsc(u32_t *high, u32_t *low); */
/* Read the cycle counter of the CPU. */
ENTRY(read_tsc)
	rdtsc				/* edx:eax = TSC */
	movl	%edx, (%rdi)
	movl	%eax, (%rsi)
	ret

/* void read_host_time_ns(u32_t *high, u32_t *low); */
/* Read the real time in ns from the host in VMware. */
ENTRY(read_host_time_ns)
	movl	$0x10001, %ecx
	rdtsc
	movl	%edx, (%rdi)
	movl	%eax, (%rsi)
	ret
