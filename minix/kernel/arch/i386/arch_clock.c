/* i386-specific clock functions. */

#include <machine/ports.h>
#include <stdint.h>

#include "kernel/clock.h"
#include "arch_proto.h"
#include "kernel/interrupt.h"
#include <minix/u64.h>

#include <sys/sched.h> /* for CP_*, CPUSTATES */
#if CPUSTATES != MINIX_CPUSTATES
/* If this breaks, the code in this file may have to be adapted accordingly. */
#error "MINIX_CPUSTATES value is out of sync with NetBSD's!"
#endif

#ifdef USE_APIC
#include "apic.h"
#endif

#include "kernel/spinlock.h"

#ifdef CONFIG_SMP
#include "kernel/smp.h"
#endif

#define CLOCK_ACK_BIT   0x80    /* PS/2 clock interrupt acknowledge bit */

/* Clock parameters. */
#define COUNTER_FREQ (2*TIMER_FREQ) /* counter frequency using square wave */
#define LATCH_COUNT     0x00    /* cc00xxxx, c = channel, x = any */
#define SQUARE_WAVE     0x36    /* ccaammmb, a = access, m = mode, b = BCD */
                                /*   11x11, 11 = LSB then MSB, x11 = sq wave */
#define TIMER_FREQ  1193182    /* clock frequency for timer in PC and AT */
#define TIMER_COUNT(freq) (TIMER_FREQ/(freq)) /* initial value for counter*/

static irq_hook_t pic_timer_hook;		/* interrupt handler hook */

static unsigned tsc_per_ms[CONFIG_MAX_CPUS];
static unsigned tsc_per_tick[CONFIG_MAX_CPUS];
static u64_t tick_tsc;		/* the TSC at the last tick of the boot CPU */

/*===========================================================================*
 *				init_8235A_timer			     *
 *===========================================================================*/
int init_8253A_timer(const unsigned freq)
{
	/* Initialize channel 0 of the 8253A timer to, e.g., 60 Hz,
	 * and register the CLOCK task's interrupt handler to be run
	 * on every clock tick.
	 */
	outb(TIMER_MODE, SQUARE_WAVE);  /* run continuously */
	outb(TIMER0, (TIMER_COUNT(freq) & 0xff)); /* timer low byte */
	outb(TIMER0, TIMER_COUNT(freq) >> 8); /* timer high byte */

	return OK;
}

/*===========================================================================*
 *				stop_8235A_timer			     *
 *===========================================================================*/
void stop_8253A_timer(void)
{
	/* Reset the clock to the BIOS rate. (For rebooting.) */
	outb(TIMER_MODE, 0x36);
	outb(TIMER0, 0);
	outb(TIMER0, 0);
}

void arch_timer_int_handler(void)
{
#ifdef USE_APIC
	if (lapic_addr)
		lapic_timer_expired();
#endif
}

/*
 * The TSC frequency from kvmclock: KVM gives the multiplier and the shift
 * that convert TSC cycles to nanoseconds (struct pvclock_vcpu_time_info).
 * Return 0 if this is not KVM or KVM has no kvmclock.
 */
#define MSR_KVM_SYSTEM_TIME_NEW	0x4b564d01
#define KVM_FEATURE_CLOCKSOURCE2	(1U << 3)
#define KVM_CLOCK_LOOPS		(1U << 30)	/* some seconds at most */

static struct pvclock_time {
	volatile u32_t version;
	u32_t pad0;
	u64_t tsc_timestamp;
	u64_t system_time;
	volatile u32_t tsc_to_system_mul;
	volatile signed char tsc_shift;
	u8_t flags;
	u8_t pad[2];
} __aligned(32) kvm_clock_page;

static int kvm_present(void)
{
	u32_t eax, ebx, ecx, edx;

	eax = 1; ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	if (!(ecx & (1U << 31)))		/* no hypervisor */
		return 0;
	eax = 0x40000000; ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	return ebx == 0x4b4d564b && ecx == 0x564b4d56 && edx == 0x4d &&
	    eax >= 0x40000001;			/* "KVMKVMKVM" */
}

static u64_t kvm_tsc_freq(void)
{
	u32_t eax, ebx, ecx, edx, mul, version, loops;
	phys_bytes phys;
	u64_t freq;
	int shift;

	if (!kvm_present())
		return 0;
	eax = 0x40000001; ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	if (!(eax & KVM_FEATURE_CLOCKSOURCE2))
		return 0;

	/* KVM writes the page some time after the write of the MSR (it can
	 * delay the update of the clock by 100 ms). An even version that is
	 * not 0 tells that the page is complete.
	 */
	phys = vir2phys(&kvm_clock_page);
	ia32_msr_write(MSR_KVM_SYSTEM_TIME_NEW, (u32_t) ((u64_t) phys >> 32),
	    (u32_t) phys | 1);
	for (loops = 0; loops < KVM_CLOCK_LOOPS; loops++) {
		version = kvm_clock_page.version;
		mul = kvm_clock_page.tsc_to_system_mul;
		shift = kvm_clock_page.tsc_shift;
		if (version != 0 && !(version & 1) &&
		    version == kvm_clock_page.version)
			break;
		mul = 0;
		arch_pause();
	}
	ia32_msr_write(MSR_KVM_SYSTEM_TIME_NEW, 0, 0);
	if (mul == 0)
		return 0;

	/* nanoseconds = ((cycles << shift) * mul) >> 32 */
	freq = (1000000000ULL << 32) / mul;
	return shift >= 0 ? freq >> shift : freq << -shift;
}

/*
 * The TSC frequency from CPUID leaf 0x15 of Intel processors: the frequency
 * of the crystal clock and the ratio of the TSC to it. Skylake and Kaby
 * Lake processors do not give the crystal frequency: it is 24 MHz.
 * Return 0 if the processor does not give the frequency.
 */
static u64_t cpuid_tsc_freq(void)
{
	u32_t eax, ebx, ecx, edx, family, model, crystal;

	eax = 0; ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	if (eax < 0x15 || ebx != 0x756e6547)	/* not "GenuineIntel" */
		return 0;

	eax = 1; ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	family = (eax >> 8) & 0xf;
	model = ((eax >> 4) & 0xf) | ((eax >> 12) & 0xf0);

	eax = 0x15; ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	if (eax == 0 || ebx == 0)
		return 0;
	crystal = ecx;
	if (crystal == 0 && family == 6 && (model == 0x4e || model == 0x5e ||
	    model == 0x8e || model == 0x9e || model == 0xa5 || model == 0xa6))
		crystal = 24000000;
	if (crystal == 0)
		return 0;
	return (u64_t) crystal * ebx / eax;
}

/*
 * The TSC frequency from channel 2 of the PIT. The function polls the
 * output of the channel, thus it does not depend on the delivery of
 * interrupts. A delay of the CPU (an SMI, or a host that does not run the
 * virtual CPU) only makes a sample longer, thus the shortest sample of
 * some samples is the best one.
 */
#define PIT_SAMPLES	5
#define PIT_SAMPLE_HZ	100			/* samples of 10 ms */
#define PIT_CH2_MODE0	0xb0	/* channel 2, LSB then MSB, mode 0 */
#define PORT_B_GATE2	0x01	/* the gate of channel 2 */
#define PORT_B_SPEAKER	0x02	/* the speaker */
#define PORT_B_OUT2	0x20	/* the output of channel 2 */

static u64_t pit_tsc_freq(void)
{
	u64_t t0, t1, best = 0;
	unsigned latch = TIMER_FREQ / PIT_SAMPLE_HZ, i, loops;
	u8_t port_b = inb(PORT_B);

	for (i = 0; i < PIT_SAMPLES; i++) {
		outb(PORT_B, (port_b & ~PORT_B_SPEAKER) | PORT_B_GATE2);
		outb(TIMER_MODE, PIT_CH2_MODE0);
		outb(TIMER2, latch & 0xff);
		outb(TIMER2, latch >> 8);
		read_tsc_64(&t0);
		for (loops = 0; !(inb(PORT_B) & PORT_B_OUT2); loops++)
			if (loops > 100000000)
				break;
		read_tsc_64(&t1);
		if (best == 0 || t1 - t0 < best)
			best = t1 - t0;
		outb(PORT_B, port_b);
	}
	return best * PIT_SAMPLE_HZ;
}

/*
 * Return the TSC frequency of this CPU. The kernel counts its time in TSC
 * cycles from this frequency. The frequency does not come from a count of
 * timer interrupts: when the host of a virtual machine is busy, the
 * interrupts come late, and the clock would be slow or fast until the
 * next boot.
 */
u64_t tsc_frequency(void)
{
	u64_t freq;

	if ((freq = kvm_tsc_freq()) != 0)
		return freq;
	if ((freq = cpuid_tsc_freq()) != 0)
		return freq;
	return pit_tsc_freq();
}

static void estimate_cpu_freq(void)
{
	u64_t cpu_freq = tsc_frequency();

	cpu_set_freq(cpuid, cpu_freq);
	cpu_info[cpuid].freq = (unsigned long)(cpu_freq / 1000000);
	BOOT_VERBOSE(cpu_print_freq(cpuid));
}

/* Set when an interrupt in kernel mode can come in halt_cpu() only. */
static int kernel_int_idle_only;

int init_local_timer(unsigned freq)
{
#ifdef USE_APIC
	/* if we know the address, lapic is enabled and we should use it */
	if (lapic_addr) {
		unsigned cpu = cpuid;
		tsc_per_ms[cpu] = (unsigned)(cpu_get_freq(cpu) / 1000);
		tsc_per_tick[cpu] = (unsigned)(cpu_get_freq(cpu) / system_hz);
		lapic_set_timer_one_shot(1000000 / system_hz);
	} else {
		DEBUGBASIC(("Initiating legacy i8253 timer\n"));
#else
	{
#endif
		init_8253A_timer(freq);
		estimate_cpu_freq();
		/* always only 1 cpu in the system */
		tsc_per_ms[0] = (unsigned long)(cpu_get_freq(0) / 1000);
		tsc_per_tick[0] = (unsigned)(cpu_get_freq(0) / system_hz);
	}

	/* From now on, only halt_cpu() enables interrupts in kernel mode. */
	kernel_int_idle_only = 1;

	if (cpu_is_bsp(cpuid)) {
		read_tsc_64(&tick_tsc);
		arch_timepage_init();
	}

	return 0;
}

/*
 * Return 1 if the TSC counts at a constant rate, also when the CPU halts,
 * and the TSCs of the CPUs agree. The CPU tells this with the invariant TSC
 * bit. KVM tells this with its stable clock bit: the TSC of the guest then
 * follows the stable TSC of the host. The kernel does not test that the
 * TSCs of the CPUs agree.
 */
static int tsc_stable(void)
{
	u32_t eax, ebx, ecx, edx;

	eax = 0x80000000; ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	if (eax >= 0x80000007) {
		eax = 0x80000007; ebx = ecx = edx = 0;
		_cpuid(&eax, &ebx, &ecx, &edx);
		if (edx & (1U << 8))		/* invariant TSC */
			return 1;
	}

	eax = 1; ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	if (!(ecx & (1U << 31)))		/* no hypervisor */
		return 0;

	eax = 0x40000000; ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	if (ebx != 0x4b4d564b || ecx != 0x564b4d56 || edx != 0x4d ||
	    eax < 0x40000001)			/* not "KVMKVMKVM" */
		return 0;

	eax = 0x40000001; ebx = ecx = edx = 0;
	_cpuid(&eax, &ebx, &ecx, &edx);
	return (eax >> 24) & 1;			/* KVM_FEATURE_CLOCKSOURCE_STABLE_BIT */
}

/*
 * Start the time page of the processes. The boot CPU counts the uptime in
 * ticks of tsc_per_tick TSC cycles from tick_tsc (see arch_ticks_elapsed()).
 * Thus the TSC at uptime 0 is fixed, and a process can compute the
 * monotonic time from the TSC. The multiplier is rounded down: then the
 * time from the page is never more than the uptime of the next tick.
 */
void arch_timepage_init(void)
{
	u64_t per_tick = tsc_per_tick[cpuid], mult;

	if (per_tick == 0 || !tsc_stable())
		return;
	mult = (1000000000ULL << 32) / ((u64_t) system_hz * per_tick);
	if (mult == 0 || mult > UINT32_MAX)
		return;

	ktimepage.tp_seq++;
	__insn_barrier();
	ktimepage.tp_version = MINIX_TIMEPAGE_VERSION;
	ktimepage.tp_mult = (u32_t) mult;
	ktimepage.tp_tsc_base = tick_tsc - (u64_t) kclockinfo.uptime * per_tick;
	ktimepage.tp_flags = MINIX_TP_MONOTONIC;
	__insn_barrier();
	ktimepage.tp_seq++;
	clock_timepage_update();
}

/*
 * The CPU took an interrupt in kernel mode at 'pc'. The handler assumes that
 * the CPU was idle: it does the time accounting of the idle process, takes
 * the big kernel lock and returns to halt_cpu() with interrupts disabled.
 * Thus after the boot, an interrupt in kernel mode must come in halt_cpu()
 * only. An interrupt in other kernel code means that this code has
 * enabled interrupts: the handler can then corrupt the state of the kernel.
 */
void kernel_int_check(vir_bytes pc)
{
	if (kernel_int_idle_only && pc != (vir_bytes) halt_cpu_hlt &&
			pc != (vir_bytes) halt_cpu_hlt + 1)
		panic("interrupt in kernel mode at 0x%lx, outside halt_cpu()",
			(unsigned long) pc);
}

unsigned arch_ticks_elapsed(void)
{
	u64_t tsc, per_tick = tsc_per_tick[cpuid];
	unsigned ticks;

	if (per_tick == 0)
		return 1;
	read_tsc_64(&tsc);
	ticks = (unsigned) ((tsc - tick_tsc) / per_tick);
	tick_tsc += ticks * per_tick;
	return ticks;
}

int arch_idle_timer_ok(void)
{
#ifdef USE_APIC
	if (lapic_addr)
		return 1;
#endif
	return 0;	/* the i8253 timer runs in periodic mode */
}

void arch_idle_timer_set(unsigned ticks)
{
#ifdef USE_APIC
	if (lapic_addr)
		lapic_set_timer_one_shot(ticks * (1000000 / system_hz));
#endif
}

void arch_timer_cancel(void)
{
#ifdef USE_APIC
	if (lapic_addr)
		lapic_cancel_timer();
#endif
}

void stop_local_timer(void)
{
#ifdef USE_APIC
	if (lapic_addr) {
		lapic_stop_timer();
		apic_eoi();
	} else
#endif
	{
		stop_8253A_timer();
	}
}

void restart_local_timer(void)
{
#ifdef USE_APIC
	if (lapic_addr) {
		lapic_restart_timer();
	}
#endif
}

int register_local_timer_handler(const irq_handler_t handler)
{
#ifdef USE_APIC
	if (lapic_addr) {
		/* Using APIC, it is configured in apic_idt_init() */
		BOOT_VERBOSE(printf("Using LAPIC timer as tick source\n"));
	} else
#endif
	{
		/* Using PIC, Initialize the CLOCK's interrupt hook. */
		pic_timer_hook.proc_nr_e = NONE;
		pic_timer_hook.irq = CLOCK_IRQ;

		put_irq_handler(&pic_timer_hook, CLOCK_IRQ, handler);
	}

	return 0;
}

void cycles_accounting_init(void)
{
#ifdef CONFIG_SMP
	unsigned cpu = cpuid;
#endif

	read_tsc_64(get_cpu_var_ptr(cpu, tsc_ctr_switch));

	get_cpu_var(cpu, cpu_last_tsc) = 0;
	get_cpu_var(cpu, cpu_last_idle) = 0;
}

/*
 * Subtract the cycles from the quantum of the process that pays for them. In
 * shared mode of the big kernel lock, other CPUs can change the quantum of
 * the same process at the same time: then subtract with an atomic operation.
 */
static void charge_quantum(struct proc *payer, u64_t cycles, int shared)
{
	u64_t left, now;

	if (!shared) {
		payer->p_cpu_time_left = cycles < payer->p_cpu_time_left ?
		    payer->p_cpu_time_left - cycles : 0;
		return;
	}
	do {
		left = payer->p_cpu_time_left;
		now = cycles < left ? left - cycles : 0;
	} while (!__sync_bool_compare_and_swap(&payer->p_cpu_time_left, left,
	    now));
}

/*
 * Add 'cycles' to the CPU time of the process, and update its CPU average.
 * Doing this at each entry and exit, and not in the clock handler, offers two
 * advantages: the time in the kernel counts, and a process that has a lot of
 * short-lasting activity gets its CPU time also if it never runs when a clock
 * tick comes. 'per_tick' is the number of cycles in a clock tick, or 0 if it
 * is not known yet.
 */
static void charge_cycles(struct proc *p, u64_t cycles, unsigned per_tick)
{
	p->p_cycles += cycles;
	p->p_tick_cycles += cycles;
	/* The clock is not exact, thus this is a loop. Most times it does not
	 * run, or it runs one time.
	 */
	while (per_tick > 0 && p->p_tick_cycles >= per_tick) {
		p->p_tick_cycles -= per_tick;

		/*
		 * The process has spent roughly a whole clock tick worth of
		 * CPU cycles.  Update its per-process CPU utilization counter.
		 * Some of the cycles may actually have been spent in a
		 * previous second, but that is not a problem.
		 */
		cpuavg_increment(&p->p_cpuavg, kclockinfo.uptime, system_hz);
	}
}

static void context_stop_mode(struct proc * p, int shared);

void context_stop(struct proc * p)
{
	context_stop_mode(p, FALSE);
}

/*
 * The entry of IPC trap 'call_nr' to 'e': take the big kernel lock in shared
 * mode if the call can use the fast path, unless another CPU waits for this
 * CPU to do a request. do_ipc() changes to exclusive mode if the fast path
 * cannot do the call (docs/ipc-without-bkl.md).
 */
void context_stop_ipc(struct proc * p, int call_nr, endpoint_t e)
{
#ifdef CONFIG_SMP
	context_stop_mode(p, ipc_may_fast(p, call_nr, e));
#else
	context_stop_mode(p, FALSE);
#endif
}

/*
 * The entry of the kernel call with message 'm_user': take the big kernel lock
 * in shared mode if the call can run in it (kernel_call_may_share()).
 */
void context_stop_kcall(struct proc * p, message *m_user)
{
#ifdef CONFIG_SMP
	context_stop_mode(p, kernel_call_may_share(p, m_user));
#else
	context_stop_mode(p, FALSE);
#endif
}

/*
 * The entry of an exception in user mode: take the big kernel lock in shared
 * mode for a page fault that can use the fast path (pagefault_may_fast()).
 */
void context_stop_exception(struct proc * p, int vector)
{
#ifdef CONFIG_SMP
	context_stop_mode(p, vector == PAGE_FAULT_VECTOR &&
	    pagefault_may_fast(p));
#else
	context_stop_mode(p, FALSE);
#endif
}

static void context_stop_mode(struct proc * p, int shared)
{
	u64_t tsc, tsc_delta;
	u64_t * __tsc_ctr_switch = get_cpulocal_var_ptr(tsc_ctr_switch);
	unsigned int cpu, counter;
	struct proc *kbill;
#ifdef CONFIG_SMP
	int must_bkl_unlock = 0;

	cpu = cpuid;

	/*
	 * This function is called only if we switch from kernel to user or idle
	 * or back. Therefore this is a perfect location to place the big kernel
	 * lock which will hopefully disappear soon.
	 *
	 * If we stop accounting for KERNEL we must unlock the BKL. If account
	 * for IDLE we must not hold the lock
	 */
	if (p == proc_addr(KERNEL)) {
		read_tsc_64(&tsc);
		get_cpu_var(cpu, kernel_ticks) += tsc - *__tsc_ctr_switch;
		must_bkl_unlock = 1;
	} else {
		u64_t bkl_tsc;
		atomic_t succ;
		
		read_tsc_64(&bkl_tsc);
		/* this only gives a good estimate */
		succ = big_kernel_lock.val;

		if (shared && !smp_sched_pending())
			bkl_lock_shared();
		else {
			shared = FALSE;
			BKL_LOCK();
		}

		read_tsc_64(&tsc);

		get_cpu_var(cpu, bkl_ticks) += tsc - bkl_tsc;
		get_cpu_var(cpu, bkl_mark[BKL_MARK_LOCK]) = tsc;
		get_cpu_var(cpu, bkl_mark[BKL_MARK_SWITCH]) = 0;
		get_cpu_var(cpu, bkl_mark[BKL_MARK_FINISH]) = 0;
		get_cpu_var(cpu, bkl_mark[BKL_MARK_CALL]) = 0;
		KTR(KTRC_LOCK, KTR_EV_LOCK, (int) (tsc - bkl_tsc), p->p_endpoint,
			0, 0);
		get_cpu_var(cpu, bkl_tries)++;
		get_cpu_var(cpu, bkl_succ) += !(!(succ == 0));

#ifdef CONFIG_SMP
		/*
		 * Since at the time we got a scheduling IPI we might have been
		 * waiting for BKL already, we may miss it due to a similar IPI to
		 * the cpu which is already waiting for us to handle its. This
		 * results in a live-lock of these two cpus.
		 *
		 * Therefore we always check if there is one pending and if so,
		 * we handle it straight away so the other cpu can continue and
		 * we do not deadlock. In shared mode no request waits.
		 */
		if (!shared)
			smp_sched_handler();
#endif
	}
#else
	read_tsc_64(&tsc);
	cpu = 0;
#endif

	tsc_delta = tsc - *__tsc_ctr_switch;

	/* The process for which the kernel did a kernel call or an IPC call. */
	kbill = get_cpu_var(cpu, kbill_kcall);
	if (kbill == NULL)
		kbill = get_cpu_var(cpu, kbill_ipc);

	if (get_cpu_var(cpu, kbill_ipc)) {
		get_cpu_var(cpu, kbill_ipc)->p_kipc_cycles += tsc_delta;
		get_cpu_var(cpu, kbill_ipc) = NULL;
	}

	if (get_cpu_var(cpu, kbill_kcall)) {
		get_cpu_var(cpu, kbill_kcall)->p_kcall_cycles += tsc_delta;
		get_cpu_var(cpu, kbill_kcall) = NULL;
	}

#ifdef CONFIG_SMP
	/*
	 * All CPUs use the KERNEL process. In shared mode of the big kernel
	 * lock, a CPU keeps its kernel cycles in a variable of its own. It
	 * gives them to the process the next time that it has exclusive mode:
	 * at the latest at the next clock tick of this CPU.
	 */
	if (must_bkl_unlock) {
		get_cpu_var(cpu, kernel_unbilled) += tsc_delta;
		if (!bkl_is_shared()) {
			charge_cycles(p, get_cpu_var(cpu, kernel_unbilled),
			    tsc_per_tick[cpu]);
			get_cpu_var(cpu, kernel_unbilled) = 0;
		}
	} else
#endif
		charge_cycles(p, tsc_delta, tsc_per_tick[cpu]);

	/*
	 * deduct the just consumed cpu cycles from the cpu time left for this
	 * process during its current quantum. Skip IDLE and other pseudo kernel
	 * tasks, except for global accounting purposes.
	 */
	if (p->p_endpoint >= 0) {
		/* On MINIX3, the "system" counter covers system processes. */
		if (p->p_priv != priv_addr(USER_PRIV_ID))
			counter = CP_SYS;
		else if (p->p_misc_flags & MF_NICED)
			counter = CP_NICE;
		else
			counter = CP_USER;

#if DEBUG_RACE
		p->p_cpu_time_left = 0;
#else
		/* A process that works with the priority of another
		 * process uses the quantum of that process (D14).
		 */
		struct proc *payer = charged_proc(p);

		charge_quantum(payer, tsc_delta, bkl_is_shared());
#endif
	} else {
		/* On MINIX3, the "interrupts" counter covers the kernel. */
		if (p->p_endpoint == IDLE)
			counter = CP_IDLE;
		else
			counter = CP_INTR;
#if !DEBUG_RACE
		/* The time of a kernel call or an IPC call counts against the
		 * quantum of the process that pays for the caller (D14): a
		 * large copy of a server (SYS_SAFECOPY) is work for its
		 * client. The entry in which a server replies ends the
		 * donation of the client: the client pays for this entry also.
		 */
		if (kbill != NULL && get_cpu_var(cpu, kbill_payer) != NULL)
			kbill = get_cpu_var(cpu, kbill_payer);
		if (kbill != NULL && kbill->p_endpoint >= 0)
			charge_quantum(charged_proc(kbill), tsc_delta,
			    bkl_is_shared());
#endif
	}

	get_cpu_var(cpu, kbill_payer) = NULL;

	get_cpu_var(cpu, tsc_per_state[counter]) += tsc_delta;

	*__tsc_ctr_switch = tsc;

#ifdef CONFIG_SMP
	if(must_bkl_unlock) {
		u64_t *m = get_cpu_var(cpu, bkl_mark);

		if (m[BKL_MARK_SWITCH] != 0 && m[BKL_MARK_FINISH] != 0 &&
		    m[BKL_MARK_CALL] != 0)
			KTR(KTRC_LOCK, KTR_EV_HOLD,
			    (int) (tsc - m[BKL_MARK_LOCK]),
			    (int) (m[BKL_MARK_CALL] - m[BKL_MARK_LOCK]),
			    (int) (m[BKL_MARK_SWITCH] - m[BKL_MARK_CALL]),
			    (int) (m[BKL_MARK_FINISH] - m[BKL_MARK_SWITCH]));
		if (bkl_is_shared())
			bkl_unlock_shared();
		else
			BKL_UNLOCK();
	}
#endif
}

void context_stop_idle(void)
{
	int is_idle;
#ifdef CONFIG_SMP
	unsigned cpu = cpuid;
#endif

	is_idle = get_cpu_var(cpu, cpu_is_idle);
	get_cpu_var(cpu, cpu_is_idle) = 0;
#ifdef CONFIG_SMP
	smp_idle_run();
#endif

	/*
	 * Start the timer for the next tick before this CPU takes the big
	 * kernel lock: the timer is a register of this CPU, and the access can
	 * be slow (a VM exit in a virtual machine). Only the boot CPU changes
	 * its tickless state. After a poll that found work, idle() did not
	 * change the timer.
	 */
	if (cpu_is_bsp(cpu) && clock_tickless()) {
		arch_timer_cancel();
		restart_local_timer();
	} else if (is_idle && get_cpu_var(cpu, idle_timer_set))
		restart_local_timer();
	get_cpu_var(cpu, idle_timer_set) = 0;

	context_stop(get_cpulocal_var_ptr(idle_proc));
	KTR(KTRC_SCHED, KTR_EV_WAKE, is_idle, 0, 0, 0);

	if (cpu_is_bsp(cpu))
		clock_idle_end();
#ifdef CONFIG_SMP
	else if (clock_tickless())
		smp_schedule(bsp_cpu_id);	/* the time must advance */
#endif
#if SPROFILE
	if (sprofiling)
		get_cpulocal_var(idle_interrupted) = 1;
#endif
}

u64_t ms_2_cpu_time(unsigned ms)
{
	return (u64_t)tsc_per_ms[cpuid] * ms;
}

unsigned cpu_time_2_ms(u64_t cpu_time)
{
	return (unsigned long)(cpu_time / tsc_per_ms[cpuid]);
}

short cpu_load(void)
{
	u64_t current_tsc, *current_idle;
	u64_t tsc_delta, idle_delta, busy;
	struct proc *idle;
	short load;
#ifdef CONFIG_SMP
	unsigned cpu = cpuid;
#endif

	u64_t *last_tsc, *last_idle;

	last_tsc = get_cpu_var_ptr(cpu, cpu_last_tsc);
	last_idle = get_cpu_var_ptr(cpu, cpu_last_idle);

	idle = get_cpu_var_ptr(cpu, idle_proc);;
	read_tsc_64(&current_tsc);
	current_idle = &idle->p_cycles; /* ptr to idle proc */

	/* calculate load since last cpu_load invocation */
	if (*last_tsc) {
		tsc_delta = current_tsc - *last_tsc;
		idle_delta = *current_idle - *last_idle;

		busy = tsc_delta - idle_delta;
		busy = busy * 100;
		load = ex64lo(busy / tsc_delta);

		if (load > 100)
			load = 100;
	} else
		load = 0;

	*last_tsc = current_tsc;
	*last_idle = *current_idle;
	return load;
}

void busy_delay_ms(int ms)
{
	u64_t cycles = ms_2_cpu_time(ms), tsc0, tsc, tsc1;
	read_tsc_64(&tsc0);
	tsc1 = tsc0 + cycles;
	do { read_tsc_64(&tsc); } while(tsc < tsc1);
	return;
}

/*
 * Return the number of clock ticks spent in each of a predefined number of
 * CPU states.
 */
void
get_cpu_ticks(unsigned int cpu, uint64_t ticks[CPUSTATES])
{
	int i;

	/* TODO: make this inter-CPU safe! */
	for (i = 0; i < CPUSTATES; i++)
		ticks[i] = get_cpu_var(cpu, tsc_per_state[i]) /
		    tsc_per_tick[cpu];
}
