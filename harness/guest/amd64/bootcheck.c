/*
 * A boot check of the amd64 kernel. The harness boots the kernel with this
 * program as the VM boot module: the kernel starts it as the first user
 * process. The program checks each way into the kernel and back:
 *
 *  - a kernel call with int (the entry of libsys before VM maps the
 *    kernel IPC routines);
 *  - a kernel call with SYSCALL, as the IPC routines of
 *    usermapped_glo_ipc.S do it;
 *  - clock interrupts that come while the program runs in user mode;
 *  - the first use of the FPU (the #NM exception);
 *  - many kernel calls with each entry: an entry that does not restore its
 *    state (for example %gs or the kernel stack) fails after some calls.
 *    The program also prints the cycles of one call on each entry.
 *
 * The program writes "PASS" or "FAIL" lines and "bootcheck: done" with the
 * diagnostics kernel call, then stops the system.
 */
#include <errno.h>
#include <minix/syslib.h>
#include <minix/sysutil.h>
#include <minix/ipc.h>
#include <minix/com.h>
#include <minix/ipcconst.h>
#include <sys/reboot.h>
#include <string.h>
#include <stdio.h>

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	failures += !ok;
}

/*
 * A kernel call with SYSCALL: %edi is the vector and %rax the message. The
 * kernel puts the result in the m_type field of the message. The kernel
 * restores only %rsp, %rip, RFLAGS, %rax and %rbx: the other registers are
 * clobbered.
 */
static void kernel_call_syscall(message *m)
{
	void *rax = m;
	long rdi = KERVEC_UM;

	/* %rdi is an input, and the kernel clears it: it is also an output. */
	__asm__ volatile(
		"pushq %%rbp\n\t"
		"syscall\n\t"
		"popq %%rbp"
		: "+a" (rax), "+D" (rdi)
		:
		: "rbx", "rcx", "rdx", "rsi", "r8", "r9", "r10", "r11",
		  "r12", "r13", "r14", "r15", "memory", "cc");
}

static void check_syscall_entry(void)
{
	static const char text[] = "bootcheck: SYSCALL entry\n";
	message m;

	memset(&m, 0, sizeof(m));
	m.m_type = SYS_DIAGCTL;
	m.m_lsys_krn_sys_diagctl.code = DIAGCTL_CODE_DIAG;
	m.m_lsys_krn_sys_diagctl.buf = (vir_bytes) text;
	m.m_lsys_krn_sys_diagctl.len = sizeof(text) - 1;
	kernel_call_syscall(&m);
	check("a kernel call with SYSCALL returns", m.m_type == OK);
}

/*
 * The uptime in clock ticks. VM maps the kernel information page, so this
 * program cannot use getticks().
 */
static clock_t uptime(void)
{
	clock_t ticks = 0;

	if (sys_times(NONE, NULL, NULL, &ticks, NULL) != OK)
		return 0;
	return ticks;
}

static void check_clock(void)
{
	clock_t start = uptime(), now;
	unsigned long spins = 0;
	volatile unsigned long work;

	/* Work in user mode until the clock interrupt changes the ticks. */
	do {
		for (work = 0; work < 100000; work++)
			;
		now = uptime();
	} while (now == start && ++spins < 100000UL);
	check("clock interrupts come in user mode", now != start);
}

static inline unsigned long long rdtsc(void)
{
	unsigned int lo, hi;

	__asm__ volatile("rdtsc" : "=a" (lo), "=d" (hi));
	return ((unsigned long long) hi << 32) | lo;
}

#define REPEAT_CALLS	10000

/* A kernel call that does little work: SYS_TIMES for no process. */
static void null_call_message(message *m)
{
	memset(m, 0, sizeof(*m));
	m->m_type = SYS_TIMES;
	m->m_lsys_krn_sys_times.endpt = NONE;
}

static void check_repeat(void)
{
	unsigned long long start, int_cycles, syscall_cycles;
	message m;
	int i, bad = 0;

	start = rdtsc();
	for (i = 0; i < REPEAT_CALLS; i++) {
		null_call_message(&m);
		_do_kernel_call_intr(&m);
		bad += (m.m_type != OK);
	}
	int_cycles = (rdtsc() - start) / REPEAT_CALLS;
	check("10000 kernel calls with int return", bad == 0);

	bad = 0;
	start = rdtsc();
	for (i = 0; i < REPEAT_CALLS; i++) {
		null_call_message(&m);
		kernel_call_syscall(&m);
		bad += (m.m_type != OK);
	}
	syscall_cycles = (rdtsc() - start) / REPEAT_CALLS;
	check("10000 kernel calls with SYSCALL return", bad == 0);

	printf("bootcheck: cycles of one kernel call: int %llu, SYSCALL %llu\n",
		int_cycles, syscall_cycles);
}

static void check_fpu(void)
{
	volatile double a = 1.5, b = 2.25;
	double c = a * b + 0.625;		/* 4.0 */

	check("the FPU works after the first use (#NM)", c == 4.0);
}

int main(void)
{
	clock_t ticks;

	check("a kernel call with int returns",
		sys_times(NONE, NULL, NULL, &ticks, NULL) == OK);
	check_syscall_entry();
	check_repeat();
	check_clock();
	check_fpu();

	printf("bootcheck: done, %d failures\n", failures);
	sys_abort(RB_POWERDOWN);
	for (;;)
		;
}
