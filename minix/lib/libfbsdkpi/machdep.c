/*
 * The machine and system values of libfbsdkpi: the identification of the
 * CPU (cpuid), the physical memory, the release, and the state of the
 * debugger and the scheduler, and the use of the FPU.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/sysctl.h>

#include <machine/cpufunc.h>
#include <machine/fpu.h>
#include <machine/md_var.h>
#include <machine/specialreg.h>
#include <x86/cputypes.h>

#include "fbsdkpi_host.h"

u_int cpu_feature;
u_int cpu_feature2;
u_int cpu_stdext_feature;
u_int cpu_id;
u_int cpu_vendor_id;
u_int cpu_clflush_line_size = 64;
char cpu_vendor[20];

long physmem;
const char osrelease[] = "15.2-RELEASE";
u_char kdb_active;
/* The system is up: the shim starts after the boot. */
int cold;
bool scheduler_stopped;

/* The shim does not allocate interrupt numbers for MSI. */
u_int first_msi_irq;
u_int num_msi_irqs;

static void
machdep_init(void *arg __unused)
{
	u_int regs[4];

	do_cpuid(0, regs);
	((u_int *)cpu_vendor)[0] = regs[1];
	((u_int *)cpu_vendor)[1] = regs[3];
	((u_int *)cpu_vendor)[2] = regs[2];
	cpu_vendor[12] = '\0';
	if (strcmp(cpu_vendor, "GenuineIntel") == 0)
		cpu_vendor_id = CPU_VENDOR_INTEL;
	else if (strcmp(cpu_vendor, "AuthenticAMD") == 0)
		cpu_vendor_id = CPU_VENDOR_AMD;
	do_cpuid(1, regs);
	cpu_id = regs[0];
	cpu_feature = regs[3];
	cpu_feature2 = regs[2];
	if (cpu_feature & CPUID_CLFSH)
		cpu_clflush_line_size = ((regs[1] >> 8) & 0xff) * 8;
	do_cpuid(0, regs);
	if (regs[0] >= 7) {
		cpuid_count(7, 0, regs);
		cpu_stdext_feature = regs[1];
	}
	physmem = (long)fbsdkpi_host_phys_pages();
}
SYSINIT(machdep, SI_SUB_CPU, SI_ORDER_FIRST, machdep_init, NULL);

/*
 * fpu_kern(9): the kernel saves the FPU state of each thread of a process
 * at a context switch, thus FreeBSD code in a process can use the FPU at
 * all times.
 */
void
fpu_kern_enter(struct thread *td __unused, struct fpu_kern_ctx *ctx __unused,
    u_int flags __unused)
{
}

int
fpu_kern_leave(struct thread *td __unused, struct fpu_kern_ctx *ctx __unused)
{

	return (0);
}

int
fpu_kern_thread(u_int flags __unused)
{

	return (0);
}

int
is_fpu_kern_thread(u_int flags __unused)
{

	return (1);
}
