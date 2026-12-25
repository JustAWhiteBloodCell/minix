#ifndef _X86_64_PROTO_H
#define _X86_64_PROTO_H

#include <machine/vm.h>

/*
 * The kernel stack of each CPU. Interrupts, exceptions and SYSCALL enter on
 * this stack. Each stack has a guard page below it.
 */
#define K_STACK_SIZE	(2 * I386_PAGE_SIZE)

#ifndef __ASSEMBLY__

/* Hardware interrupt handlers. */
void hwint00(void);
void hwint01(void);
void hwint02(void);
void hwint03(void);
void hwint04(void);
void hwint05(void);
void hwint06(void);
void hwint07(void);
void hwint08(void);
void hwint09(void);
void hwint10(void);
void hwint11(void);
void hwint12(void);
void hwint13(void);
void hwint14(void);
void hwint15(void);

/* Exception handlers, in numerical order. */
void divide_error (void);
void single_step_exception (void);
void nmi (void);
void breakpoint_exception (void);
void overflow (void);
void bounds_check (void);
void inval_opcode (void);
void copr_not_available (void);
void double_fault(void);
void copr_seg_overrun(void);
void inval_tss(void);
void segment_not_present(void);
void stack_exception(void);
void general_protection(void);
void page_fault(void);
void copr_error(void);
void alignment_check(void);
void machine_check(void);
void simd_exception(void);

void restore_user_context_int(struct proc *);
void restore_user_context_syscall(struct proc *);

/* Software interrupt and SYSCALL handlers. */
void ipc_entry_softint_orig(void);
void ipc_entry_softint_um(void);
void ipc_entry_syscall(void);
void kernel_call_entry_orig(void);
void kernel_call_entry_um(void);

/* exception.c */
struct exception_frame {
	reg_t	vector;		/* which interrupt vector was triggered */
	reg_t	errcode;	/* zero if the exception has no error code */
	reg_t	eip;		/* rip */
	reg_t	cs;
	reg_t	eflags;		/* rflags */
	reg_t	esp;		/* rsp: long mode saves it also in a nested trap */
	reg_t	ss;
};

void exception(struct exception_frame * frame);

/* klib.S */
__dead void monitor(void);
__dead void reset(void);
/* Stops a VMware virtual machine. Returns on other machines. */
void poweroff_vmware_clihlt(void);
__dead void x86_triplefault(void);
reg_t read_cr0(void);
reg_t read_cr2(void);
void write_cr0(unsigned long value);
unsigned long read_cr4(void);
void write_cr4(unsigned long value);
void write_cr3(unsigned long value);
unsigned long read_cpu_flags(void);
phys_bytes vir2phys(void *);
void phys_insb(u16_t port, vir_bytes buf, size_t count);
void phys_insw(u16_t port, vir_bytes buf, size_t count);
void phys_outsb(u16_t port, vir_bytes buf, size_t count);
void phys_outsw(u16_t port, vir_bytes buf, size_t count);
reg_t read_cr3(void);
void reload_cr3(void);
void i386_invlpg(vir_bytes linaddr);
vir_bytes phys_memset(phys_bytes ph, u32_t c, phys_bytes bytes);
void ia32_msr_read(u32_t reg, u32_t * hi, u32_t * lo);
void ia32_msr_write(u32_t reg, u32_t hi, u32_t lo);
u64_t tsc_frequency(void);
void fninit(void);
void clts(void);
void fxsave(void *);
int fxrstor(void *);
void xsave(void *);
int xrstor(void *);
int __fxrstor_end(void *);
int __frstor_failure(void *);
unsigned short fnstsw(void);
void fnstcw(unsigned short* cw);
void x86_lgdt(void *);
void x86_ltr(u32_t);
void x86_lidt(void *);
void x86_load_kerncs(void);
void x86_load_ds(u32_t);
void x86_load_ss(u32_t);
void x86_load_es(u32_t);
void x86_load_fs(u32_t);
void x86_load_gs(u32_t);

/* ipc functions in usermapped_glo_ipc.S */
int usermapped_send_softint(endpoint_t dest, message *m_ptr);
int usermapped_receive_softint(endpoint_t src, message *m_ptr, int *status_ptr);
int usermapped_sendrec_softint(endpoint_t src_dest, message *m_ptr);
int usermapped_sendnb_softint(endpoint_t dest, message *m_ptr);
int usermapped_replyrec_softint(endpoint_t dest, message *m_ptr, int *status_ptr);
int usermapped_notify_softint(endpoint_t dest);
int usermapped_do_kernel_call_softint(message *m_ptr);
int usermapped_senda_softint(asynmsg_t *table, size_t count);
int usermapped_park_softint(endpoint_t unpark, struct minix_park *mp);
int usermapped_unpark_softint(endpoint_t lwp_or_count, const endpoint_t *lwps);
int usermapped_pool_receive_softint(endpoint_t src, message *m_ptr, int *status_ptr);
int usermapped_pool_sendnb_softint(endpoint_t dest, message *m_ptr);
int usermapped_pool_replyrec_softint(endpoint_t dest, message *m_ptr, int *status_ptr);
int usermapped_faultrec_softint(endpoint_t dest, message *m_ptr, int *status_ptr);
int usermapped_waitaddr_softint(struct minix_waitaddr *mw);
int usermapped_wakeaddr_softint(int count, vir_bytes addr);
int usermapped_addrkey_softint(struct minix_addrkey *ak);

int usermapped_send_syscall(endpoint_t dest, message *m_ptr);
int usermapped_receive_syscall(endpoint_t src, message *m_ptr, int *status_ptr);
int usermapped_sendrec_syscall(endpoint_t src_dest, message *m_ptr);
int usermapped_sendnb_syscall(endpoint_t dest, message *m_ptr);
int usermapped_replyrec_syscall(endpoint_t dest, message *m_ptr, int *status_ptr);
int usermapped_notify_syscall(endpoint_t dest);
int usermapped_do_kernel_call_syscall(message *m_ptr);
int usermapped_senda_syscall(asynmsg_t *table, size_t count);
int usermapped_park_syscall(endpoint_t unpark, struct minix_park *mp);
int usermapped_unpark_syscall(endpoint_t lwp_or_count, const endpoint_t *lwps);
int usermapped_pool_receive_syscall(endpoint_t src, message *m_ptr, int *status_ptr);
int usermapped_pool_sendnb_syscall(endpoint_t dest, message *m_ptr);
int usermapped_pool_replyrec_syscall(endpoint_t dest, message *m_ptr, int *status_ptr);
int usermapped_faultrec_syscall(endpoint_t dest, message *m_ptr, int *status_ptr);
int usermapped_waitaddr_syscall(struct minix_waitaddr *mw);
int usermapped_wakeaddr_syscall(int count, vir_bytes addr);
int usermapped_addrkey_syscall(struct minix_addrkey *ak);

void switch_k_stack(void * esp, void (* continuation)(void));

void __switch_address_space(struct proc * p, struct proc ** __ptproc);
#define switch_address_space(proc)	\
	__switch_address_space(proc, get_cpulocal_var_ptr(ptproc))

void refresh_tlb(void);

/* protect.c */
struct tss_s {		/* the 64-bit TSS */
  u32_t reserved0;
  u64_t sp0;		/* stack pointer on entry to ring 0 */
  u64_t sp1;
  u64_t sp2;
  u64_t reserved1;
  u64_t ist[7];		/* interrupt stack table */
  u64_t reserved2;
  u16_t reserved3;
  u16_t iobase;
/* u8_t iomap[0]; */
} __attribute__((packed));

/*
 * The per-CPU area. KERNEL_GS_BASE of each CPU points to its area. The
 * SYSCALL entry reads the area with %gs between two swapgs instructions;
 * at all other times %gs has the base of user mode.
 */
struct x86_64_percpu {
  reg_t kstack;		/* the top of the kernel stack (as tss.sp0) */
  reg_t scratch;	/* the user %rsp during the SYSCALL entry */
  reg_t cpu;		/* the cpu id */
} __aligned(64);

extern struct x86_64_percpu x86_64_percpu[CONFIG_MAX_CPUS];

void cpu_init_syscall_msrs(unsigned cpu);
void cpu_check_syscall_msrs(unsigned cpu);
void cpu_init_pat(void);

void enable_iop(struct proc *pp);
u32_t read_cs(void);
u32_t read_ds(void);
u32_t read_ss(void);

void add_memmap(kinfo_t *cbi, u64_t addr, u64_t len);
phys_bytes alloc_lowest(kinfo_t *cbi, phys_bytes len);
void cut_memmap(kinfo_t *cbi, phys_bytes start, phys_bytes end);
phys_bytes pg_roundup(phys_bytes b);
void pg_info(reg_t *, u64_t **);
void pg_clear(void);
void pg_directmap(kinfo_t *);
void *pg_framebuffer(void);
void pg_vmdirectmap(kinfo_t *);
phys_bytes pg_load(void);
void pg_map(phys_bytes phys, vir_bytes vaddr, vir_bytes vaddr_end, kinfo_t *cbi);
void pg_mapkernel(void);

/* The kernel reaches all physical memory through the direct map. */
#define PHYS_TO_VIR(ph)	((void *)((vir_bytes)(ph) + X86_64_DIRECT_MAP_BASE))

/* prototype of an interrupt vector table entry */
struct gate_table_s {
	void(*gate) (void);
	unsigned char vec_nr;
	unsigned char privilege;
};

/* copies an array of vectors to the IDT. The last vector must be zero filled */
void idt_copy_vectors(struct gate_table_s * first);
void idt_copy_vectors_pic(void);
void kernel_int_check(vir_bytes pc);
extern char halt_cpu_hlt[];
void idt_reload(void);

EXTERN void * k_stacks_start;
extern void * k_stacks;

#define get_k_stack_top(cpu)	((void *)(((char*)(k_stacks)) \
					+ 2 * ((cpu) + 1) * K_STACK_SIZE))

void mfence(void);
#define barrier()	do { mfence(); } while(0)

#define get_stack_frame(__X)	((reg_t)__builtin_frame_address(0))

/*
 * sets up TSS for a cpu and assigns kernel stack and cpu id
 */
int tss_init(unsigned cpu, void * kernel_stack);
void load_tls(const struct proc *p);
extern int fsgsbase_on;

void int_gate_idt(unsigned vec_nr, vir_bytes offset, unsigned dpl_type);

void __copy_msg_from_user_end(void);
void __copy_msg_to_user_end(void);
void __user_copy_msg_pointer_failure(void);

int platform_tbl_checksum_ok(void *ptr, unsigned int length);
int platform_tbl_ptr(phys_bytes start, phys_bytes end, unsigned
	increment, void * buff, unsigned size, phys_bytes * phys_addr, int ((*
	cmp_f)(void *)));

/* functions defined in architecture-independent kernel source. */
#include "kernel/proto.h"

#endif /* __ASSEMBLY__ */

#endif
