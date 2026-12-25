/* system dependent functions for use inside the whole kernel. */

#include <unistd.h>
#include <ctype.h>
#include <string.h>
#include <machine/cmos.h>
#include <machine/bios.h>
#include <machine/cpu.h>
#include <minix/portio.h>
#include <minix/cpufeature.h>
#include <assert.h>
#include <signal.h>
#include <machine/vm.h>

#include <minix/u64.h>

#include "archconst.h"
#include "oxpcie.h"

#include "glo.h"

#ifdef USE_APIC
#include "apic.h"
#endif

#ifdef USE_ACPI
#include "acpi.h"
#endif

/* set MP and NE flags to handle FPU exceptions in native mode. */
#define CR0_MP_NE	(I386_CR0_MP | I386_CR0_NE)

void * k_stacks;

static void ser_debug(int c);
static void ser_dump_vfs(void);

#ifdef CONFIG_SMP
static void ser_dump_proc_cpu(void);
#endif
#if !CONFIG_OXPCIE
static void ser_init(void);
#endif

/*
 * Enable the global pages. The kernel maps its image and the direct map with
 * the global bit (pg_utils.c), and these mappings are the same in all address
 * spaces. With CR4.PGE, a %cr3 load does not flush their TLB entries: the
 * kernel does not refill them after each switch between processes. The
 * kernel does not change these mappings after the boot.
 */
static void global_pages_init(void)
{
	write_cr4(read_cr4() | I386_CR4_PGE);
}

/*
 * Enable RDFSBASE, WRFSBASE, RDGSBASE and WRGSBASE in user mode if the CPU
 * has them (CPUID leaf 7, EBX bit 0). Programs of other systems use them
 * when CPUID shows them: the run-time linker of FreeBSD sets its TLS base
 * with WRFSBASE. A process can then change its bases of %fs and %gs without
 * the kernel. Each entry from user mode saves the two bases in the process
 * (SAVE_FSGS_BASE in sconst.h), and load_tls() loads them again. The kernel
 * uses %gs only between the two swapgs instructions of the SYSCALL entry, so
 * a base that a process sets does not change the kernel.
 */
#define CPUID7_EBX_FSGSBASE	0x00000001

int fsgsbase_on;

static void fsgsbase_init(void)
{
	u32_t eax, ebx, ecx, edx;

	eax = 0;
	ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	if (eax < 7)
		return;
	eax = 7;
	ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	if (!(ebx & CPUID7_EBX_FSGSBASE))
		return;
	write_cr4(read_cr4() | I386_CR4_FSGSBASE);
	fsgsbase_on = 1;
}

/*
 * The kernel turns on AVX for processes when the CPU has it: it sets
 * CR4.OSXSAVE and the x87, SSE and AVX bits of XCR0, and saves and loads
 * the FPU state of a process with XSAVE and XRSTOR. Without AVX the kernel
 * uses FXSAVE and FXRSTOR. All CPUs use the same method (fpu_xsave).
 */
#define CPUID1_ECX_XSAVE	(1 << 26)
#define CPUID1_ECX_AVX		(1 << 28)
#define XCR0_X87		0x1
#define XCR0_SSE		0x2
#define XCR0_AVX		0x4
#define XSTATE_BV_OFFSET	512	/* the parts that the XSAVE image has */
#define XSAVE_YMM_OFFSET	576	/* the upper halves of the YMM registers */
#define FPU_CW_DEFAULT		0x037f	/* the x87 control word after FNINIT */
#define FPU_MXCSR_DEFAULT	0x1f80	/* all SIMD exceptions masked */

static int fpu_xsave;		/* use XSAVE and XRSTOR */
static int fpu_boot_done;	/* the boot CPU has done fpu_init() */

/*
 * The FPU state of a process before it uses the FPU: the state after
 * FNINIT, with MXCSR at its default value, and all SSE and AVX registers 0.
 * In the XSAVE header, XSTATE_BV is 0: XRSTOR then sets the initial state of
 * each part. The kernel loads this state when a process uses the FPU for the
 * first time, so that the process does not get the registers of the process
 * that used the FPU before it.
 */
static char fpu_clean_state[FPU_AREA_SIZE] __aligned(FPUALIGN);

static void xsetbv(u32_t reg, u64_t value)
{
	__asm__ volatile ("xsetbv" : : "c" (reg), "a" ((u32_t) value),
	    "d" ((u32_t) (value >> 32)));
}

static void fpu_xsave_init(void)
{
	u32_t eax, ebx, ecx, edx;

	eax = 1;
	ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	if (!(ecx & CPUID1_ECX_XSAVE) || !(ecx & CPUID1_ECX_AVX)) {
		if (fpu_xsave)
			panic("the boot CPU has AVX and a CPU does not");
		return;
	}

	write_cr4(read_cr4() | I386_CR4_OSXSAVE);
	xsetbv(0, XCR0_X87 | XCR0_SSE | XCR0_AVX);

	/* The size of the XSAVE image for the parts in XCR0. */
	eax = 0xd;
	ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	if (ebx > FPU_AREA_SIZE)
		panic("XSAVE image of %u bytes is larger than %u", ebx,
		    FPU_AREA_SIZE);

	if (!fpu_boot_done)
		fpu_xsave = 1;
	else if (!fpu_xsave)
		panic("a CPU has AVX and the boot CPU does not");
}

void fpu_init(void)
{
	struct xfp_save *clean = (struct xfp_save *) fpu_clean_state;

	/* All x86_64 processors have an FPU with FXSAVE and SSE. Set CR0_NE
	 * and CR0_MP to handle FPU exceptions in native mode, and enable
	 * FXSAVE and the SIMD exception.
	 */
	fninit();
	write_cr0(read_cr0() | CR0_MP_NE);
	write_cr4(read_cr4() | I386_CR4_OSFXSR | I386_CR4_OSXMMEXCPT);
	fpu_xsave_init();
	get_cpulocal_var(fpu_presence) = 1;

	clean->fp_control = FPU_CW_DEFAULT;
	clean->fp_mxcsr = FPU_MXCSR_DEFAULT;
	fpu_boot_done = 1;

	/* Each CPU calls fpu_init() once, after paging is on. */
	global_pages_init();
	fsgsbase_init();
}

/*
 * XSAVE does not write a part that is in its initial state: it clears the
 * bit of the part in XSTATE_BV, and the memory keeps old values. The kernel
 * copies the FXSAVE part of the image to signal contexts and to mcontext:
 * write the initial values of the x87 and SSE parts, so that the image
 * shows the real registers.
 */
static void xsave_fill_legacy(char *state)
{
	struct xfp_save *xfp = (struct xfp_save *) state;
	u64_t *xstate_bv = (u64_t *) (state + XSTATE_BV_OFFSET);

	if (!(*xstate_bv & XCR0_X87)) {
		xfp->fp_control = FPU_CW_DEFAULT;
		xfp->fp_status = 0;
		xfp->fp_tag = 0;
		xfp->fp_opcode = 0;
		xfp->fp_rip = 0;
		xfp->fp_rdp = 0;
		memset(xfp->fp_st_regs, 0, sizeof(xfp->fp_st_regs));
	}
	if (!(*xstate_bv & XCR0_SSE))
		memset(xfp->fp_xreg_word, 0, sizeof(xfp->fp_xreg_word));
	if (!(*xstate_bv & XCR0_AVX))
		memset(state + XSAVE_YMM_OFFSET, 0, FPU_EXT_YMM_SIZE);
	*xstate_bv |= XCR0_X87 | XCR0_SSE | XCR0_AVX;
}

void save_local_fpu(struct proc *pr, int retain)
{
	char *state = pr->p_seg.fpu_state;

	/* Save process FPU context. If the 'retain' flag is set, keep the FPU
	 * state as is. If the flag is not set, the state is undefined upon
	 * return, and the caller is responsible for reloading a proper state.
	 */

	if(!is_fpu())
		return;

	assert(state);

	if (fpu_xsave) {
		xsave(state);
		xsave_fill_legacy(state);
	} else
		fxsave(state);
}

/*
 * The number of bytes that a signal frame needs below it for the AVX part of
 * the FPU state (see struct fpu_ext), or 0 without AVX.
 */
size_t fpu_sigframe_ext_size(void)
{
	return fpu_xsave ? FPU_EXT_YMM_SIZE : 0;
}

/*
 * Copy the AVX part of the saved FPU state of process 'rp' to address 'addr'
 * of the process, and tell where it is in the FXSAVE part of the signal
 * context 'sc'. With 'addr' 0 the context gets no AVX part.
 */
int fpu_sigframe_ext_save(struct proc *caller, struct proc *rp,
	union fpu_state_u *sc, vir_bytes addr)
{
	struct fpu_ext *ext = (struct fpu_ext *) sc->xfp_regs.fp_sw_reserved;
	int r;

	memset(sc->xfp_regs.fp_sw_reserved, 0,
	    sizeof(sc->xfp_regs.fp_sw_reserved));
	if (!fpu_xsave || addr == 0)
		return OK;

	if ((r = data_copy_vmcheck(caller, KERNEL,
	    (vir_bytes) rp->p_seg.fpu_state + XSAVE_YMM_OFFSET,
	    rp->p_endpoint, addr, FPU_EXT_YMM_SIZE)) != OK)
		return r;
	ext->fe_magic = FPU_EXT_MAGIC;
	ext->fe_size = FPU_EXT_YMM_SIZE;
	ext->fe_addr = addr;
	return OK;
}

/*
 * Load the FPU state of process 'rp' from signal context 'sc': the FXSAVE
 * part, and the AVX part from the address that the context gives.  A
 * context without an AVX part keeps the AVX part of the saved state.
 */
int fpu_write_sigcontext(struct proc *caller, struct proc *rp,
	const union fpu_state_u *sc)
{
	const struct fpu_ext *ext =
	    (const struct fpu_ext *) sc->xfp_regs.fp_sw_reserved;
	char ymm[FPU_EXT_YMM_SIZE];
	int r, have_ymm = 0;

	if (fpu_xsave && ext->fe_magic == FPU_EXT_MAGIC &&
	    ext->fe_size == FPU_EXT_YMM_SIZE) {
		if ((r = data_copy_vmcheck(caller, rp->p_endpoint,
		    (vir_bytes) ext->fe_addr, KERNEL, (vir_bytes) ymm,
		    sizeof(ymm))) != OK)
			return r;
		have_ymm = 1;
	}

	fpu_write_legacy(rp, sc);
	if (have_ymm) {
		memcpy(rp->p_seg.fpu_state + XSAVE_YMM_OFFSET, ymm,
		    sizeof(ymm));
		*(u64_t *) (rp->p_seg.fpu_state + XSTATE_BV_OFFSET) |=
		    XCR0_AVX;
	}
	return OK;
}

/*
 * Write the FXSAVE part (x87 and SSE) of the FPU state of process 'pr', for
 * example from an mcontext. The AVX part does not change.
 */
void fpu_write_legacy(struct proc *pr, const void *src)
{
	char *state = pr->p_seg.fpu_state;
	u64_t *xstate_bv;

	memcpy(state, src, FPU_XFP_SIZE);
	if (fpu_xsave) {
		/* XRSTOR loads the x87 and SSE parts from the image only if
		 * their bits in XSTATE_BV are set.
		 */
		xstate_bv = (u64_t *) (state + XSTATE_BV_OFFSET);
		*xstate_bv |= XCR0_X87 | XCR0_SSE;
	}
}

void save_fpu(struct proc *pr)
{
#ifdef CONFIG_SMP
	if (cpuid != pr->p_cpu) {
		/*
		 * The FPU state is in memory if the CPU of the process does
		 * not have it, or saved it before it became idle. The other
		 * CPU changes its FPU owner and fpu_saved only with the big
		 * kernel lock, which this CPU holds.
		 */
		if (get_cpu_var(pr->p_cpu, fpu_owner) != pr ||
		    get_cpu_var(pr->p_cpu, fpu_saved))
			return;

		/* Make the CPU of the process save the FPU state. */
		smp_schedule_cpu_stop(pr);
		smp_schedule_cpu_go(pr);
		return;
	}
#endif

	if (get_cpulocal_var(fpu_owner) == pr) {
		disable_fpu_exception();
		save_local_fpu(pr, TRUE /*retain*/);
	}
}

/* reserve a chunk of memory for fpu state; every one has to
 * be FPUALIGN-aligned.
 */
static char fpu_state[NR_PROCS][FPU_AREA_SIZE] __aligned(FPUALIGN);

void arch_proc_reset(struct proc *pr)
{
	char *v = NULL;
	struct stackframe_s reg;

	assert(pr->p_nr < NR_PROCS);

	if(pr->p_nr >= 0) {
		v = fpu_state[pr->p_nr];
		/* verify alignment */
		assert(!((vir_bytes)v % FPUALIGN));
		/* initialize state */
		memset(v, 0, FPU_AREA_SIZE);
	}

	/* Clear process state. */
        memset(&reg, 0, sizeof(pr->p_reg));
        if(iskerneln(pr->p_nr))
        	reg.psw = INIT_TASK_PSW;
        else
        	reg.psw = INIT_PSW;

	pr->p_seg.fpu_state = v;
	pr->p_seg.p_tls_base = 0;
	pr->p_seg.p_gs_base = 0;

	/* Initialize the fundamentals that are (initially) the same for all
	 * processes - the segment selectors it gets to use.
	 */
	pr->p_reg.cs = USER_CS_SELECTOR;
	pr->p_reg.ss = USER_DS_SELECTOR;

	/* set full context and make sure it gets restored */
	arch_proc_setcontext(pr, &reg, 0, KTS_FULLCONTEXT);
}

void arch_set_secondary_ipc_return(struct proc *p, vir_bytes val)
{
	p->p_reg.bx = val;
}

int restore_fpu(struct proc *pr)
{
	int failed;
	char *state = pr->p_seg.fpu_state;

	assert(state);

	if(!proc_used_fpu(pr)) {
		memcpy(state, fpu_clean_state, FPU_AREA_SIZE);
		pr->p_misc_flags |= MF_FPU_INITIALIZED;
	}
	failed = fpu_xsave ? xrstor(state) : fxrstor(state);
	if (failed)
		return EINVAL;

	return OK;
}

void cpu_identify(void)
{
	u32_t eax, ebx, ecx, edx;
	unsigned cpu = cpuid;
	
	eax = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);

	if (ebx == INTEL_CPUID_GEN_EBX && ecx == INTEL_CPUID_GEN_ECX &&
			edx == INTEL_CPUID_GEN_EDX) {
		cpu_info[cpu].vendor = CPU_VENDOR_INTEL;
	} else if (ebx == AMD_CPUID_GEN_EBX && ecx == AMD_CPUID_GEN_ECX &&
			edx == AMD_CPUID_GEN_EDX) {
		cpu_info[cpu].vendor = CPU_VENDOR_AMD;
	} else
		cpu_info[cpu].vendor = CPU_VENDOR_UNKNOWN;

	if (eax == 0) 
		return;

	eax = 1;
	_cpuid(&eax, &ebx, &ecx, &edx);

	cpu_info[cpu].family = (eax >> 8) & 0xf;
	if (cpu_info[cpu].family == 0xf)
		cpu_info[cpu].family += (eax >> 20) & 0xff;
	cpu_info[cpu].model = (eax >> 4) & 0xf;
	if (cpu_info[cpu].model == 0xf || cpu_info[cpu].model == 0x6)
		cpu_info[cpu].model += ((eax >> 16) & 0xf) << 4 ;
	cpu_info[cpu].stepping = eax & 0xf;
	cpu_info[cpu].flags[0] = ecx;
	cpu_info[cpu].flags[1] = edx;
}

void arch_init(void)
{
	k_stacks = (void*) &k_stacks_start;
	assert(!((vir_bytes) k_stacks % K_STACK_SIZE));

#ifndef CONFIG_SMP
	/*
	 * use stack 0 and cpu id 0 on a single processor machine, SMP
	 * configuration does this in smp_init() for all cpus at once
	 */
	tss_init(0, get_k_stack_top(0));
#endif

#if !CONFIG_OXPCIE
	ser_init();
#endif

#ifdef USE_ACPI
	acpi_init();
#endif

#if defined(USE_APIC) && !defined(CONFIG_SMP)
	if (config_no_apic) {
		DEBUGBASIC(("APIC disabled, using legacy PIC\n"));
	}
	else if (!apic_single_cpu_init()) {
		DEBUGBASIC(("APIC not present, using legacy PIC\n"));
	}
#endif

	/* Reserve some BIOS ranges */
	cut_memmap(&kinfo, BIOS_MEM_BEGIN, BIOS_MEM_END);
	cut_memmap(&kinfo, BASE_MEM_TOP, UPPER_MEM_END);
}

/*===========================================================================*
 *				do_ser_debug				     * 
 *===========================================================================*/
void do_ser_debug(void)
{
	u8_t c, lsr;

#if CONFIG_OXPCIE
	{
		int oxin;
		if((oxin = oxpcie_in()) >= 0)
		ser_debug(oxin);
	}
#endif

	lsr= inb(COM1_LSR);
	if (!(lsr & LSR_DR))
		return;
	c = inb(COM1_RBR);
	ser_debug(c);
}

static void ser_dump_queue_cpu(unsigned cpu)
{
	int q;
	struct proc ** rdy_head;
	
	rdy_head = get_cpu_var(cpu, run_q_head);

	for(q = 0; q < NR_SCHED_QUEUES; q++) {
		struct proc *p;
		if(rdy_head[q])	 {
			printf("%2d: ", q);
			for(p = rdy_head[q]; p; p = p->p_nextready) {
				printf("%s / %d  ", p->p_name, p->p_endpoint);
			}
			printf("\n");
		}
	}
}

static void ser_dump_queues(void)
{
#ifdef CONFIG_SMP
	unsigned cpu;

	printf("--- run queues ---\n");
	for (cpu = 0; cpu < ncpus; cpu++) {
		printf("CPU %d :\n", cpu);
		ser_dump_queue_cpu(cpu);
	}
#else
	ser_dump_queue_cpu(0);
#endif
}

#ifdef CONFIG_SMP
static void dump_bkl_usage(void)
{
	unsigned cpu;

	printf("--- BKL usage ---\n");
	for (cpu = 0; cpu < ncpus; cpu++) {
		printf("cpu %3d kernel ticks 0x%x%08x bkl ticks 0x%x%08x succ %d tries %d\n", cpu,
				ex64hi(get_cpu_var(cpu, kernel_ticks)),
				ex64lo(get_cpu_var(cpu, kernel_ticks)),
				ex64hi(get_cpu_var(cpu, bkl_ticks)),
				ex64lo(get_cpu_var(cpu, bkl_ticks)),
				get_cpu_var(cpu, bkl_succ),
				get_cpu_var(cpu, bkl_tries));
	}
}

static void reset_bkl_usage(void)
{
	unsigned cpu;

	for (cpu = 0; cpu < CONFIG_MAX_CPUS; cpu++) {
		get_cpu_var(cpu, kernel_ticks) = 0;
		get_cpu_var(cpu, bkl_ticks) = 0;
		get_cpu_var(cpu, bkl_tries) = 0;
		get_cpu_var(cpu, bkl_succ) = 0;
	}
}
#endif

static void ser_debug(const int c)
{
	serial_debug_active = 1;

	switch(c)
	{
	case 'Q':
		minix_shutdown(0);
		NOT_REACHABLE;
#ifdef CONFIG_SMP
	case 'B':
		dump_bkl_usage();
		break;
	case 'b':
		reset_bkl_usage();
		break;
#endif
	case '1':
		ser_dump_proc();
		break;
	case '2':
		ser_dump_queues();
		break;
#ifdef CONFIG_SMP
	case '4':
		ser_dump_proc_cpu();
		break;
#endif
	case '5':
		ser_dump_vfs();
		break;
#if DEBUG_TRACE
#define TOGGLECASE(ch, flag)				\
	case ch: {					\
		if(verboseflags & flag)	{		\
			verboseflags &= ~flag;		\
			printf("%s disabled\n", #flag);	\
		} else {				\
			verboseflags |= flag;		\
			printf("%s enabled\n", #flag);	\
		}					\
		break;					\
		}
	TOGGLECASE('8', VF_SCHEDULING)
	TOGGLECASE('9', VF_PICKPROC)
#endif
#ifdef USE_APIC
	case 'I':
		dump_apic_irq_state();
		break;
#endif
	}
	serial_debug_active = 0;
}

#if DEBUG_SERIAL

static void ser_dump_vfs(void)
{
	/* Notify VFS it has to generate stack traces. Kernel can't do that as
	 * it's not aware of user space threads.
	 */
	mini_notify(proc_addr(KERNEL), VFS_PROC_NR);
}

#ifdef CONFIG_SMP
static void ser_dump_proc_cpu(void)
{
	struct proc *pp;
	unsigned cpu;

	for (cpu = 0; cpu < ncpus; cpu++) {
		printf("CPU %d processes : \n", cpu);
		for (pp= BEG_USER_ADDR; pp < END_PROC_ADDR; pp++) {
			if (isemptyp(pp) || pp->p_cpu != cpu)
				continue;
			print_proc(pp);
		}
	}
}
#endif

#endif /* DEBUG_SERIAL */

#if SPROFILE

int arch_init_profile_clock(const u32_t freq)
{
  int r;
  /* Set CMOS timer frequency. */
  outb(RTC_INDEX, RTC_REG_A);
  outb(RTC_IO, RTC_A_DV_OK | freq);
  /* Enable CMOS timer interrupts. */
  outb(RTC_INDEX, RTC_REG_B);
  r = inb(RTC_IO);
  outb(RTC_INDEX, RTC_REG_B); 
  outb(RTC_IO, r | RTC_B_PIE);
  /* Mandatory read of CMOS register to enable timer interrupts. */
  outb(RTC_INDEX, RTC_REG_C);
  inb(RTC_IO);

  return CMOS_CLOCK_IRQ;
}

void arch_stop_profile_clock(void)
{
  int r;
  /* Disable CMOS timer interrupts. */
  outb(RTC_INDEX, RTC_REG_B);
  r = inb(RTC_IO);
  outb(RTC_INDEX, RTC_REG_B);  
  outb(RTC_IO, r & ~RTC_B_PIE);
}

void arch_ack_profile_clock(void)
{
  /* Mandatory read of CMOS register to re-enable timer interrupts. */
  outb(RTC_INDEX, RTC_REG_C);
  inb(RTC_IO);
}

#endif

void arch_do_syscall(struct proc *proc)
{
  /* do_ipc assumes that it's running because of the current process */
  assert(proc == get_cpulocal_var(proc_ptr));
  /* Make the system call, for real this time. */
  assert(proc->p_misc_flags & MF_SC_DEFER);
  proc->p_reg.retreg =
	  do_ipc(proc->p_defer.r1, proc->p_defer.r2, proc->p_defer.r3);
}

struct proc * arch_finish_switch_to_user(void)
{
	char * stk;
	struct proc * p;

#ifdef CONFIG_SMP
	stk = (char *)tss[cpuid].sp0;
#else
	stk = (char *)tss[0].sp0;
#endif
	/* set pointer to the process to run on the stack */
	p = get_cpulocal_var(proc_ptr);
	*((reg_t *)stk) = (reg_t) p;

	/* make sure IF is on in FLAGS so that interrupts won't be disabled
	 * once p's context is restored.
	 */
        p->p_reg.psw |= IF_MASK;

	/* Set TRACEBIT state properly. */
	if(p->p_misc_flags & MF_STEP)
        	p->p_reg.psw |= TRACEBIT;
	else
        	p->p_reg.psw &= ~TRACEBIT;

	return p;
}

void arch_proc_setcontext(struct proc *p, struct stackframe_s *state,
	int isuser, int trap_style)
{
	if(isuser) {
		/* Restore user bits of psw from sc, maintain system bits
		 * from proc.
		 */
		state->psw  =  (state->psw & X86_FLAGS_USER) |
			(p->p_reg.psw & ~X86_FLAGS_USER);
	}

	/* someone wants to totally re-initialize process state */
	assert(sizeof(p->p_reg) == sizeof(*state));
	if(state != &p->p_reg) {
		memcpy(&p->p_reg, state, sizeof(*state));
	}

	/* further code is instructed to not touch the context
	 * any more
	 */
	p->p_misc_flags |= MF_CONTEXT_SET;

	/* on x86 this requires returning using iret (KTS_INT)
	 * so that the full context is restored instead of relying on
	 * the userspace doing it (as it would do on SYSEXIT).
	 * as ESP and EIP are also reset, userspace won't try to
	 * restore bogus context after returning.
	 *
	 * if the process is not blocked, or the kernel will ignore
	 * our trap style, we needn't panic but things will probably
	 * not go well for the process (restored context will be ignored)
	 * and the situation should be debugged.
	 */
	if(!(p->p_rts_flags)) {
		printf("WARNINIG: setting full context of runnable process\n");
		print_proc(p);
		util_stacktrace();
	}
	if(p->p_seg.p_kern_trap_style == KTS_NONE)
		printf("WARNINIG: setting full context of out-of-kernel process\n");
	p->p_seg.p_kern_trap_style = trap_style;
}

void restore_user_context(struct proc *p)
{
	int trap_style = p->p_seg.p_kern_trap_style;
#if 0
#define TYPES 10
	static int restores[TYPES], n = 0;

	if(trap_style >= 0 && trap_style < TYPES)
		restores[trap_style]++;

	if(!(n++ % 500000)) {
		int t;
		for(t = 0; t < TYPES; t++)
			if(restores[t])
				printf("%d: %d   ", t, restores[t]);
		printf("\n");
	}
#endif

	p->p_seg.p_kern_trap_style = KTS_NONE;

	load_tls(p);

	if(trap_style == KTS_SYSCALL) {
		restore_user_context_syscall(p);
		NOT_REACHABLE;
	}

        switch(trap_style) {
                case KTS_NONE:
                        panic("no entry trap style known");
                case KTS_INT_HARD:
                case KTS_INT_UM:
                case KTS_FULLCONTEXT:
                case KTS_INT_ORIG:
			restore_user_context_int(p);
			NOT_REACHABLE;
                default:
                        panic("unknown trap style recorded");
                        NOT_REACHABLE;
        }

        NOT_REACHABLE;
}

void fpu_sigcontext(struct proc *pr, struct sigframe_sigcontext *fr, struct sigcontext *sc)
{
	int fp_error;

	fp_error = sc->sc_fpu_state.xfp_regs.fp_status &
		~sc->sc_fpu_state.xfp_regs.fp_control;

	if (fp_error & 0x001) {      /* Invalid op */
		/*
		 * swd & 0x240 == 0x040: Stack Underflow
		 * swd & 0x240 == 0x240: Stack Overflow
		 * User must clear the SF bit (0x40) if set
		 */
		fr->sf_code = FPE_FLTINV;
	} else if (fp_error & 0x004) {
		fr->sf_code = FPE_FLTDIV; /* Divide by Zero */
	} else if (fp_error & 0x008) {
		fr->sf_code = FPE_FLTOVF; /* Overflow */
	} else if (fp_error & 0x012) {
		fr->sf_code = FPE_FLTUND; /* Denormal, Underflow */
	} else if (fp_error & 0x020) {
		fr->sf_code = FPE_FLTRES; /* Precision */
	} else {
		fr->sf_code = 0;  /* XXX - probably should be used for FPE_INTOVF or
				  * FPE_INTDIV */
	}
}

reg_t arch_get_sp(struct proc *p) { return p->p_reg.sp; }

#if !CONFIG_OXPCIE
static void ser_init(void)
{
	unsigned char lcr;
	unsigned divisor;

	/* keep BIOS settings if cttybaud is not set */
	if (kinfo.serial_debug_baud <= 0) return;

	/* set DLAB to make baud accessible */
	lcr = LCR_8BIT | LCR_1STOP | LCR_NPAR;
	outb(COM1_LCR, lcr | LCR_DLAB);

	/* set baud rate */
	divisor = UART_BASE_FREQ / kinfo.serial_debug_baud;
	if (divisor < 1) divisor = 1;
	if (divisor > 65535) divisor = 65535;
	
	outb(COM1_DLL, divisor & 0xff);
	outb(COM1_DLM, (divisor >> 8) & 0xff);

	/* clear DLAB */
	outb(COM1_LCR, lcr);
}
#endif
