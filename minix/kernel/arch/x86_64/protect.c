/* This file contains the code that initializes long mode: the global
 * descriptor table, the task state segment of each CPU, the interrupt
 * descriptor table and the SYSCALL MSRs. It also loads VM, the first boot
 * process, into the boot page table.
 */

#include <assert.h>
#include <string.h>

#include <minix/cpufeature.h>
#include <sys/types.h>
#include "kernel/kernel.h"

#include "arch_proto.h"

#include <sys/exec.h>
#include <libexec.h>

/* The VGA text buffer, through the direct map. */
char *video_mem = (char *) PHYS_TO_VIR(MULTIBOOT_VIDEO_BUFFER);

/* Storage for gdt, idt and tss. */
struct segdesc_s gdt[GDT_SIZE] __aligned(DESC_SIZE);
struct gatedesc_s idt[IDT_SIZE] __aligned(16);
struct tss_s tss[CONFIG_MAX_CPUS] __aligned(16);

/* The top of the kernel stack of each CPU, for the SYSCALL entry. */
struct x86_64_percpu x86_64_percpu[CONFIG_MAX_CPUS];

int prot_init_done = 0;

phys_bytes vir2phys(void *vir)
{
	extern char _kern_offset;	/* in kernel.lds */
	vir_bytes v = (vir_bytes) vir;

	if (v >= X86_64_KERNEL_BASE)
		return v - (vir_bytes) &_kern_offset;
	assert(v >= X86_64_DIRECT_MAP_BASE);
	return v - X86_64_DIRECT_MAP_BASE;
}

/*===========================================================================*
 *				enable_iop				     *
 *===========================================================================*/
void enable_iop(struct proc *pp)
{
/* Allow a user process to use I/O instructions. Set the I/O Permission
 * Level bits in the psw to 3, the privilege of user processes.
 */
  pp->p_reg.psw |= IOPL_MASK;
}

/*===========================================================================*
 *				load_tls				     *
 *===========================================================================*/
void load_tls(const struct proc *p)
{
/* Set the base of %fs to the TLS base of process 'p', and the base of %gs
 * to its base of %gs. Only the SYSCALL entry uses %gs in the kernel, between
 * two swapgs instructions, so the base of %gs stays the base of the process.
 * With CR4.FSGSBASE a process can change the bases itself, thus a copy of
 * the last values does not tell the values in the CPU: write them each time,
 * with the fast instructions.
 */
  static reg_t tls_base[CONFIG_MAX_CPUS], gs_base[CONFIG_MAX_CPUS];
  unsigned cpu = cpuid;

  if (fsgsbase_on) {
	__asm__ volatile("wrfsbase %0" : : "r" (p->p_seg.p_tls_base));
	__asm__ volatile("wrgsbase %0" : : "r" (p->p_seg.p_gs_base));
	return;
  }

  if (tls_base[cpu] != p->p_seg.p_tls_base) {
	ia32_msr_write(AMD_MSR_FS_BASE, p->p_seg.p_tls_base >> 32,
		(u32_t) p->p_seg.p_tls_base);
	tls_base[cpu] = p->p_seg.p_tls_base;
  }
  if (gs_base[cpu] != p->p_seg.p_gs_base) {
	ia32_msr_write(AMD_MSR_GS_BASE, p->p_seg.p_gs_base >> 32,
		(u32_t) p->p_seg.p_gs_base);
	gs_base[cpu] = p->p_seg.p_gs_base;
  }
}

/*===========================================================================*
 *				init_segment				     *
 *===========================================================================*/
static void init_segment(int index, int privilege, int code)
{
/* Build a code or data descriptor. In long mode the CPU ignores the base
 * and the limit; a code segment has the L bit.
 */
  struct segdesc_s *d = &gdt[index];

  memset(d, 0, sizeof(*d));
  d->limit_low = 0xFFFF;
  d->granularity = GRANULAR | LIMIT_HIGH;
  d->access = (privilege << DPL_SHIFT) | PRESENT | SEGMENT | ACCESSED;
  if (code) {
	d->access |= EXECUTABLE | READABLE;
	d->granularity |= LONG_MODE;
  } else {
	d->access |= WRITEABLE;
	d->granularity |= DEFAULT;
  }
}

static struct gate_table_s gate_table_pic[] = {
	{ hwint00, VECTOR( 0), INTR_PRIVILEGE },
	{ hwint01, VECTOR( 1), INTR_PRIVILEGE },
	{ hwint02, VECTOR( 2), INTR_PRIVILEGE },
	{ hwint03, VECTOR( 3), INTR_PRIVILEGE },
	{ hwint04, VECTOR( 4), INTR_PRIVILEGE },
	{ hwint05, VECTOR( 5), INTR_PRIVILEGE },
	{ hwint06, VECTOR( 6), INTR_PRIVILEGE },
	{ hwint07, VECTOR( 7), INTR_PRIVILEGE },
	{ hwint08, VECTOR( 8), INTR_PRIVILEGE },
	{ hwint09, VECTOR( 9), INTR_PRIVILEGE },
	{ hwint10, VECTOR(10), INTR_PRIVILEGE },
	{ hwint11, VECTOR(11), INTR_PRIVILEGE },
	{ hwint12, VECTOR(12), INTR_PRIVILEGE },
	{ hwint13, VECTOR(13), INTR_PRIVILEGE },
	{ hwint14, VECTOR(14), INTR_PRIVILEGE },
	{ hwint15, VECTOR(15), INTR_PRIVILEGE },
	{ NULL, 0, 0}
};

static struct gate_table_s gate_table_exceptions[] = {
	{ divide_error, DIVIDE_VECTOR, INTR_PRIVILEGE },
	{ single_step_exception, DEBUG_VECTOR, INTR_PRIVILEGE },
	{ nmi, NMI_VECTOR, INTR_PRIVILEGE },
	{ breakpoint_exception, BREAKPOINT_VECTOR, USER_PRIVILEGE },
	{ overflow, OVERFLOW_VECTOR, USER_PRIVILEGE },
	{ bounds_check, BOUNDS_VECTOR, INTR_PRIVILEGE },
	{ inval_opcode, INVAL_OP_VECTOR, INTR_PRIVILEGE },
	{ copr_not_available, COPROC_NOT_VECTOR, INTR_PRIVILEGE },
	{ double_fault, DOUBLE_FAULT_VECTOR, INTR_PRIVILEGE },
	{ copr_seg_overrun, COPROC_SEG_VECTOR, INTR_PRIVILEGE },
	{ inval_tss, INVAL_TSS_VECTOR, INTR_PRIVILEGE },
	{ segment_not_present, SEG_NOT_VECTOR, INTR_PRIVILEGE },
	{ stack_exception, STACK_FAULT_VECTOR, INTR_PRIVILEGE },
	{ general_protection, PROTECTION_VECTOR, INTR_PRIVILEGE },
	{ page_fault, PAGE_FAULT_VECTOR, INTR_PRIVILEGE },
	{ copr_error, COPROC_ERR_VECTOR, INTR_PRIVILEGE },
	{ alignment_check, ALIGNMENT_CHECK_VECTOR, INTR_PRIVILEGE },
	{ machine_check, MACHINE_CHECK_VECTOR, INTR_PRIVILEGE },
	{ simd_exception, SIMD_EXCEPTION_VECTOR, INTR_PRIVILEGE },
	{ ipc_entry_softint_orig, IPC_VECTOR_ORIG, USER_PRIVILEGE },
	{ kernel_call_entry_orig, KERN_CALL_VECTOR_ORIG, USER_PRIVILEGE },
	{ ipc_entry_softint_um, IPC_VECTOR_UM, USER_PRIVILEGE },
	{ kernel_call_entry_um, KERN_CALL_VECTOR_UM, USER_PRIVILEGE },
	{ NULL, 0, 0}
};

int tss_init(unsigned cpu, void * kernel_stack)
{
	struct tss_s * t = &tss[cpu];
	int index = TSS_INDEX(cpu);
	vir_bytes base = (vir_bytes) t;
	u32_t limit = sizeof(struct tss_s) - 1;
	struct segdesc_s *d = &gdt[index];

	/* A TSS descriptor of long mode: two GDT slots. */
	memset(d, 0, 2 * sizeof(*d));
	d->limit_low = limit;
	d->base_low = base;
	d->base_middle = base >> 16;
	d->access = PRESENT | (INTR_PRIVILEGE << DPL_SHIFT) | TSS_TYPE;
	d->granularity = (limit >> 16) & LIMIT_HIGH;
	d->base_high = base >> 24;
	*(u32_t *)&d[1] = base >> 32;

	/* Build TSS. */
	memset(t, 0, sizeof(*t));
	t->iobase = sizeof(struct tss_s);	/* empty i/o permissions map */

	/*
	 * make space for process pointer and cpu id and point to the first
	 * usable word
	 */
	t->sp0 = ((vir_bytes) kernel_stack) - X86_STACK_TOP_RESERVED;
	x86_64_percpu[cpu].kstack = t->sp0;
	x86_64_percpu[cpu].cpu = cpu;
	/*
	 * set the cpu id at the top of the stack so we know on which cpu is
	 * this stack in use when we trap to kernel
	 */
	*((reg_t *)(t->sp0 + 1 * sizeof(reg_t))) = cpu;

#ifdef USE_WATCHDOG
	/*
	 * The NMI stack (IST 1) of the CPU is the lower half of the stack
	 * area of the CPU (get_k_stack_top()). Its top also has the cpu id,
	 * for cpuid in the NMI handler. The boot stack has no NMI stack: the
	 * watchdog starts after each CPU has its stack area.
	 */
	if (kernel_stack == get_k_stack_top(cpu)) {
		vir_bytes nmi_top = (vir_bytes) kernel_stack - K_STACK_SIZE;

		t->ist[0] = nmi_top - X86_STACK_TOP_RESERVED;
		*((reg_t *)(t->ist[0] + 1 * sizeof(reg_t))) = cpu;
	}
#endif

	return SEG_SELECTOR(index);
}

/*
 * Set the SYSCALL MSRs of the calling CPU, which is 'cpu'. STAR has the
 * kernel CS and the base of the user selectors (see archconst.h). LSTAR is
 * the entry; FMASK clears IF, TF, DF and AC on entry. KERNEL_GS_BASE points
 * to the per-CPU area of 'cpu', which has the kernel stack for swapgs.
 * Each CPU must call this function for itself: the MSRs are not shared.
 */
void cpu_init_syscall_msrs(unsigned cpu)
{
	u32_t msr_lo, msr_hi;
	vir_bytes entry = (vir_bytes) ipc_entry_syscall;
	vir_bytes base = (vir_bytes) &x86_64_percpu[cpu];

	ia32_msr_read(AMD_MSR_EFER, &msr_hi, &msr_lo);
	msr_lo |= AMD_EFER_SCE;
	ia32_msr_write(AMD_MSR_EFER, msr_hi, msr_lo);

	ia32_msr_write(AMD_MSR_STAR,
	  ((u32_t)USER_CS32_SELECTOR << 16) | (u32_t)KERN_CS_SELECTOR, 0);
	ia32_msr_write(AMD_MSR_LSTAR, entry >> 32, (u32_t) entry);
	ia32_msr_write(AMD_MSR_FMASK, 0, 0x47700);

	ia32_msr_write(AMD_MSR_KERNEL_GS_BASE, base >> 32, (u32_t) base);
	ia32_msr_write(AMD_MSR_GS_BASE, 0, 0);
}

/*
 * Set the page attribute table (PAT) of the calling CPU. PCD and PWT
 * together give uncached memory, and neither gives write-back, as after a
 * reset. PWT without PCD gives write-combining, in place of write-through:
 * VM uses it for device memory that a driver maps with write-combining.
 * When the CPU starts, no page table entry has PWT without PCD. All CPUs
 * must have the same table.
 */
void cpu_init_pat(void)
{
	ia32_msr_write(IA32_MSR_PAT, IA32_PAT_HI, IA32_PAT_LO);
}

/*
 * Make sure that the SYSCALL entry of the calling CPU uses the per-CPU area,
 * and thus the kernel stack, of 'cpu'. If two CPUs use the same stack, the
 * kernel state is corrupted.
 */
void cpu_check_syscall_msrs(unsigned cpu)
{
	u32_t hi, lo;
	vir_bytes base = (vir_bytes) &x86_64_percpu[cpu];

	ia32_msr_read(AMD_MSR_KERNEL_GS_BASE, &hi, &lo);
	if ((((u64_t) hi << 32) | lo) != base)
		panic("CPU %u: SYSCALL uses the per-CPU area 0x%x%08x, not %p",
			cpu, hi, lo, (void *) base);
	if (x86_64_percpu[cpu].kstack != tss[cpu].sp0)
		panic("CPU %u: the per-CPU area has the stack 0x%lx, not 0x%lx",
			cpu, (unsigned long) x86_64_percpu[cpu].kstack,
			(unsigned long) tss[cpu].sp0);
}

void int_gate(struct gatedesc_s *tab,
	unsigned vec_nr, vir_bytes offset, unsigned dpl_type)
{
/* Build descriptor for an interrupt gate. */
  struct gatedesc_s *idp;

  idp = &tab[vec_nr];
  memset(idp, 0, sizeof(*idp));
  idp->offset_low = offset;
  idp->selector = KERN_CS_SELECTOR;
  idp->p_dpl_type = dpl_type;
  idp->offset_middle = offset >> 16;
  idp->offset_high = offset >> 32;
#ifdef USE_WATCHDOG
  /* The NMI of the watchdog uses the NMI stack of the CPU (tss_init()). */
  if (vec_nr == NMI_VECTOR)
	idp->ist = 1;
#endif
}

void int_gate_idt(unsigned vec_nr, vir_bytes offset, unsigned dpl_type)
{
	int_gate(idt, vec_nr, offset, dpl_type);
}

void idt_copy_vectors(struct gate_table_s * first)
{
	struct gate_table_s *gtp;
	for (gtp = first; gtp->gate; gtp++) {
		int_gate(idt, gtp->vec_nr, (vir_bytes) gtp->gate,
				PRESENT | INT_GATE_TYPE |
				(gtp->privilege << DPL_SHIFT));
	}
}

void idt_copy_vectors_pic(void)
{
	idt_copy_vectors(gate_table_pic);
}

void idt_init(void)
{
	idt_copy_vectors_pic();
	idt_copy_vectors(gate_table_exceptions);
}

struct desctableptr_s gdt_desc, idt_desc;

void idt_reload(void)
{
	x86_lidt(&idt_desc);
}

multiboot_module_t *bootmod(int pnr)
{
	int i;

	assert(pnr >= 0);

	/* Search for desired process in boot process
	 * list. The first NR_TASKS ones do not correspond
	 * to a module, however, so we don't search those.
	 */
	for(i = NR_TASKS; i < NR_BOOT_PROCS; i++) {
		int p;
		p = i - NR_TASKS;
		if(image[i].proc_nr == pnr) {
			assert(p < MULTIBOOT_MAX_MODS);
			assert(p < kinfo.mbi.mi_mods_count);
			return &kinfo.module_list[p];
		}
	}

	panic("boot module %d not found", pnr);
}

int booting_cpu = 0;

void prot_load_selectors(void)
{
  /* this function is called by both prot_init by the BSP and
   * the early AP booting code by secondary CPU's.
   * everything is set up the same except for the TSS that is per-CPU.
   */
  x86_lgdt(&gdt_desc);	/* Load gdt */
  idt_init();
  idt_reload();
  x86_ltr(TSS_SELECTOR(booting_cpu));
  cpu_init_syscall_msrs(booting_cpu);
  cpu_init_pat();

  x86_load_kerncs();
  x86_load_ds(KERN_DS_SELECTOR);
  x86_load_es(KERN_DS_SELECTOR);
  x86_load_ss(KERN_DS_SELECTOR);
  x86_load_fs(0);
  x86_load_gs(0);
}

/*===========================================================================*
 *				prot_init				     *
 *===========================================================================*/
void prot_init(void)
{
  extern char k_boot_stktop;

  memset(gdt, 0, sizeof(gdt));
  memset(idt, 0, sizeof(idt));

  /* Build GDT, IDT, IDT descriptors. */
  gdt_desc.base = (vir_bytes) gdt;
  gdt_desc.limit = sizeof(gdt)-1;
  idt_desc.base = (vir_bytes) idt;
  idt_desc.limit = sizeof(idt)-1;

  init_segment(KERN_CS_INDEX, INTR_PRIVILEGE, 1);
  init_segment(KERN_DS_INDEX, INTR_PRIVILEGE, 0);
  init_segment(USER_DS_INDEX, USER_PRIVILEGE, 0);
  init_segment(USER_CS_INDEX, USER_PRIVILEGE, 1);
  tss_init(0, &k_boot_stktop);

  prot_load_selectors();

  /* Make the final boot page table: the direct map and the kernel. The
   * lower half is empty; arch_boot_proc() maps VM there.
   */
  pg_clear();
  pg_directmap(&kinfo);
  pg_mapkernel();
  pg_load();

  prot_init_done = 1;
}

static size_t alloc_for_vm = 0;

void arch_post_init(void)
{
  /* Let memory mapping code know what's going on at bootstrap time */
  struct proc *vm;
  vm = proc_addr(VM_PROC_NR);
  get_cpulocal_var(ptproc) = vm;
  pg_info(&vm->p_seg.p_cr3, &vm->p_seg.p_cr3_v);
}

static int libexec_pg_alloc(struct exec_info *execi, vir_bytes vaddr, size_t len)
{
        pg_map(PG_ALLOCATEME, vaddr, vaddr+len, &kinfo);
	pg_load();
        memset((char *) vaddr, 0, len);
	alloc_for_vm += len;
        return OK;
}

void arch_boot_proc(struct boot_image *ip, struct proc *rp)
{
	multiboot_module_t *mod;
	struct ps_strings *psp;
	char *sp;

	if(rp->p_nr < 0) return;

	mod = bootmod(rp->p_nr);

	/* Important special case: we put VM in the bootstrap pagetable
	 * so it can run.
	 */

	if(rp->p_nr == VM_PROC_NR) {
		struct exec_info execi;

		memset(&execi, 0, sizeof(execi));

		/* exec parameters */
		execi.stack_high = kinfo.user_sp;
		execi.stack_size = 64 * 1024;	/* not too crazy as it must be preallocated */
		execi.proc_e = ip->endpoint;
		execi.hdr = PHYS_TO_VIR(mod->mod_start);
		execi.filesize = execi.hdr_len = mod->mod_end - mod->mod_start;
		strlcpy(execi.progname, ip->proc_name, sizeof(execi.progname));
		execi.frame_len = 0;

		/* callbacks for use in the kernel */
		execi.copymem = libexec_copy_memcpy;
		execi.clearmem = libexec_clear_memset;
		execi.allocmem_prealloc_junk = libexec_pg_alloc;
		execi.allocmem_prealloc_cleared = libexec_pg_alloc;
		execi.allocmem_ondemand = libexec_pg_alloc;
		execi.clearproc = NULL;

		/* parse VM ELF binary and alloc/map it into bootstrap pagetable */
		if(libexec_load_elf(&execi) != OK)
			panic("VM loading failed");
		pg_vmdirectmap(&kinfo);
		pg_load();

		/* Setup a ps_strings struct on the stack, pointing to the
		 * following argv, envp. */
		sp = (char *)execi.stack_high;
		sp -= sizeof(struct ps_strings);
		psp = (struct ps_strings *) sp;

		/* Take the stack pointer down three words to give startup code
		 * something to use as "argc", "argv" and "envp".
		 */
		sp -= 3 * sizeof(void *);

		// linear address space, so it is available.
		psp->ps_argvstr = (char **)(sp + sizeof(void *));
		psp->ps_nargvstr = 0;
		psp->ps_envstr = psp->ps_argvstr + 1;
		psp->ps_nenvstr = 0;

		arch_proc_init(rp, execi.pc, (vir_bytes)sp,
			execi.stack_high - sizeof(struct ps_strings),
			ip->proc_name);

		/* Free VM blob that was just copied into existence. */
		add_memmap(&kinfo, mod->mod_start, mod->mod_end-mod->mod_start);
		mod->mod_end = mod->mod_start = 0;

		/* Remember them */
		kinfo.vm_allocated_bytes = alloc_for_vm;
	}
}
