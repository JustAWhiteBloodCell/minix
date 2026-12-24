/*
 * The MINIX kernel calls of the shim.
 *
 * The shim cannot use the IPC functions of the kernel page (as libc does):
 * the kernel sends a SYSCALL to the shim if its return address is outside
 * the region of the shim. Thus the SYSCALL instruction must be in the shim.
 * The arguments are as in usermapped_glo_ipc.S of the kernel. The kernel
 * returns %rax and %rbx and clears all other registers except %rsp; the
 * asm keeps %rbp itself, because the compiler can use it.
 */
#include "shim.h"

#include <minix/ipcconst.h>

/* Do the kernel call 'call' with 'ep' in %eax and 'arg' in %rbx. Return
 * %eax.
 */
static int
ipc_syscall(int call, endpoint_t ep, void *arg)
{
	uint64_t rax = (uint32_t) ep, rbx = (uint64_t) arg;
	uint64_t rsi = (uint64_t) call, rdi = IPCVEC_UM;

	__asm__ volatile(
		"pushq	%%rbp\n\t"
		"syscall\n\t"
		"popq	%%rbp"
		: "+a" (rax), "+b" (rbx), "+S" (rsi), "+D" (rdi)
		:
		: "rcx", "rdx", "r8", "r9", "r10", "r11", "r12", "r13",
		  "r14", "r15", "memory", "cc");
	return (int) rax;
}

int
shim_ipc_sendrec(endpoint_t endpoint, message *msg)
{
	return ipc_syscall(SENDREC, endpoint, msg);
}

int
shim_ipc_park(endpoint_t unpark, struct minix_park *mp)
{
	return ipc_syscall(PARK, unpark, mp);
}

int
shim_ipc_unpark(endpoint_t lwp, const endpoint_t *lwps)
{
	return ipc_syscall(UNPARK, lwp, (void *) lwps);
}

int
shim_ipc_waitaddr(struct minix_waitaddr *mw)
{
	return ipc_syscall(WAITADDR, 0, mw);
}

int
shim_ipc_wakeaddr(int count, vir_bytes addr)
{
	return ipc_syscall(WAKEADDR, count, (void *) addr);
}

int
shim_ipc_addrkey(struct minix_addrkey *ak)
{
	return ipc_syscall(ADDRKEY, 0, ak);
}

/* The kernel information page, as in ipc_minix_kerninfo.S of libc. */
struct minix_kerninfo *
shim_kerninfo(void)
{
	uint64_t rax = 0, rbx = 0;

	__asm__ volatile("int	%[vec]"
		: "+a" (rax), "+b" (rbx)
		: [vec] "i" (IPCVEC_INTR), "c" (MINIX_KERNINFO)
		: "memory", "cc");
	return (struct minix_kerninfo *) rbx;
}
