/*
 * APIC handling routines. APIC is a requirement for SMP
 */
#include <assert.h>
#include <stdint.h>

#include <unistd.h>
#include <minix/portio.h>

#include <minix/syslib.h>
#include <machine/cmos.h>

#include <minix/u64.h>

#include "apic.h"
#include "apic_asm.h"
#include "kernel/clock.h"
#include "glo.h"
#include "hw_intr.h"

#include "acpi.h"

#ifdef USE_WATCHDOG
#include "kernel/watchdog.h"
#endif

#define APIC_ENABLE		0x100
#define APIC_FOCUS_DISABLED	(1 << 9)
#define APIC_SIV		0xFF

#define APIC_TDCR_2	0x00
#define APIC_TDCR_4	0x01
#define APIC_TDCR_8	0x02
#define APIC_TDCR_16	0x03
#define APIC_TDCR_32	0x08
#define APIC_TDCR_64	0x09
#define APIC_TDCR_128	0x0a
#define APIC_TDCR_1	0x0b

#define IS_SET(mask)		(mask)
#define IS_CLEAR(mask)		0

#define APIC_LVTT_VECTOR_MASK	0x000000FF
#define APIC_LVTT_DS_PENDING	(1 << 12)
#define APIC_LVTT_MASK		(1 << 16)
#define APIC_LVTT_TM		(1 << 17)

#define APIC_LVT_IIPP_MASK	0x00002000
#define APIC_LVT_IIPP_AH	0x00002000
#define APIC_LVT_IIPP_AL	0x00000000

#define APIC_LVT_TM_ONESHOT	IS_CLEAR(APIC_LVTT_TM)
#define APIC_LVT_TM_PERIODIC	IS_SET(APIC_LVTT_TM)

#define IOAPIC_REGSEL		0x0
#define IOAPIC_RW		0x10

#define APIC_ICR_DM_MASK		0x00000700
#define APIC_ICR_VECTOR			APIC_LVTT_VECTOR_MASK
#define APIC_ICR_DM_FIXED		(0 << 8)
#define APIC_ICR_DM_LOWEST_PRIORITY	(1 << 8)
#define APIC_ICR_DM_SMI			(2 << 8)
#define APIC_ICR_DM_RESERVED		(3 << 8)
#define APIC_ICR_DM_NMI			(4 << 8)
#define APIC_ICR_DM_INIT		(5 << 8)
#define APIC_ICR_DM_STARTUP		(6 << 8)
#define APIC_ICR_DM_EXTINT		(7 << 8)

#define APIC_ICR_DM_PHYSICAL		(0 << 11)
#define APIC_ICR_DM_LOGICAL		(1 << 11)

#define APIC_ICR_DELIVERY_PENDING	(1 << 12)

#define APIC_ICR_INT_POLARITY		(1 << 13)
#define APIC_ICR_INTPOL_LOW		IS_SET(APIC_ICR_INT_POLARITY)
#define APIC_ICR_INTPOL_HIGH		IS_CLEAR(APIC_ICR_INT_POLARITY)

#define APIC_ICR_LEVEL_ASSERT		(1 << 14)
#define APIC_ICR_LEVEL_DEASSERT		(0 << 14)

#define APIC_ICR_TRIGGER		(1 << 15)
#define APIC_ICR_TM_LEVEL		IS_SET(APIC_ICR_TRIGGER)
#define APIC_ICR_TM_EDGE		IS_CLEAR(APIC_ICR_TRIGGER)

#define APIC_ICR_INT_MASK		(1 << 16)

#define APIC_ICR_DEST_FIELD		(0 << 18)
#define APIC_ICR_DEST_SELF		(1 << 18)
#define APIC_ICR_DEST_ALL		(2 << 18)
#define APIC_ICR_DEST_ALL_BUT_SELF	(3 << 18)

#define IA32_APIC_BASE	0x1b
#define IA32_APIC_BASE_X2APIC_BIT	10
#define IA32_APIC_BASE_ENABLE_BIT	11

#define X2APIC_MSR_ICR	0x830	/* the 64-bit interrupt command register */

/* FIXME we should spread the irqs across as many priority levels as possible
 * due to buggy hw */
#define LAPIC_VECTOR(irq)	(IRQ0_VECTOR +(irq))

#define IOAPIC_IRQ_STATE_MASKED 0x1

/* currently only 2 interrupt priority levels are used */
#define SPL0				0x0
#define	SPLHI				0xF


struct io_apic io_apic[MAX_NR_IOAPICS];
unsigned nioapics;

struct irq;
typedef void (* eoi_method_t)(struct irq *);

struct irq {
	struct io_apic * 	ioa;
	unsigned		pin;
	unsigned		vector;
	eoi_method_t		eoi;
	unsigned		state;
};

static struct irq io_apic_irq[NR_IRQ_VECTORS];

/*
 * The IRQs for message signaled interrupts (MSI). A PCI device sends its MSI
 * as a write to the local APIC of the boot CPU. Thus an MSI has no pin that
 * the kernel can mask: the kernel masks it in software. An MSI that comes
 * while its IRQ is masked is pending, and the kernel sends it again to itself
 * (an IPI) when the IRQ is unmasked.
 */
struct msi_irq {
	int		used;
	endpoint_t	owner;		/* the process that allocated the IRQ */
	int		masked;
	int		pending;
};

static struct msi_irq msi_irq[NR_MSI_IRQS];

#define is_msi_irq(irq)	\
	((irq) >= MSI_IRQ_BASE && (irq) < MSI_IRQ_BASE + NR_MSI_IRQS)
#define msi_of_irq(irq)	(&msi_irq[(irq) - MSI_IRQ_BASE])

#define MSI_ADDR_BASE		0xfee00000	/* the local APIC window */
#define MSI_ADDR_DEST_SHIFT	12		/* the destination APIC ID */
#define MSI_DEST_MAX		0xff

/* 
 * to make APIC work if SMP is not configured, we need to set the maximal number
 * of CPUS to 1, cpuid to return 0 and the current cpu is always BSP
 */
#ifdef CONFIG_SMP

#include "kernel/smp.h"

#endif

#include "kernel/spinlock.h"

#define lapic_read_icr1(x)	lapic_read(LAPIC_ICR1)

#define is_boot_apic(apicid)	((apicid) == bsp_lapic_id)

#define VERBOSE_APIC(x) x

int ioapic_enabled;
vir_bytes lapic_addr_vaddr;
vir_bytes lapic_addr;
vir_bytes lapic_eoi_addr;
int bsp_lapic_id;

/*
 * 1 if the local APICs use the x2APIC mode. The BSP selects the mode when it
 * enables its local APIC, before it starts the other CPUs; each other CPU
 * enables the same mode before its first access to its local APIC.
 */
int x2apic_mode;


static unsigned apic_imcrp;
static const unsigned nlints = 0;

void arch_eoi(void)
{
	apic_eoi();
}

/*
 * FIXME this should be a cpulocal variable but there are some problems with
 * arch specific cpulocals. As this variable is write-once-read-only it is ok to
 * have at as an array until we resolve the cpulocals properly
 */
static u32_t lapic_bus_freq[CONFIG_MAX_CPUS];

/*
 * The count of the local APIC timer of each CPU that was left when the CPU
 * stopped the timer to become idle. 0 if the timer runs or had expired.
 */
static u32_t lapic_timer_left[CONFIG_MAX_CPUS];

/*
 * 1 if the timer of the CPU runs: the kernel set a count and the interrupt
 * did not come yet. lapic_restart_timer() reads this flag on each return to
 * user mode. A read of the count register of the timer is slow in a virtual
 * machine (an exit to the hypervisor). If the timer expires while the kernel
 * runs with interrupts disabled, the flag stays set until the interrupt
 * comes at the next return to user mode; then the next return starts the
 * timer again.
 */
static int lapic_timer_armed[CONFIG_MAX_CPUS];
static int lapic_timer_periodic[CONFIG_MAX_CPUS];	/* 1: periodic mode */

/*
 * 1 if the divide register and the LVT timer register of the CPU are set
 * for the one-shot timer. Then a write of the initial count starts the
 * timer, with one register access instead of three.
 */
static int lapic_timer_one_shot_set[CONFIG_MAX_CPUS];
/* the probe period will be roughly 100ms */

#define IOAPIC_IOREGSEL	0x0
#define IOAPIC_IOWIN	0x10

static u32_t ioapic_read(vir_bytes ioa_base, u32_t reg)
{
	*((volatile u32_t *)(ioa_base + IOAPIC_IOREGSEL)) = (reg & 0xff);
	return *(volatile u32_t *)(ioa_base + IOAPIC_IOWIN);
}

static void ioapic_write(vir_bytes ioa_base, u8_t reg, u32_t val)
{
	*((volatile u32_t *)(ioa_base + IOAPIC_IOREGSEL)) = reg;
	*((volatile u32_t *)(ioa_base + IOAPIC_IOWIN)) = val;
}

void lapic_microsec_sleep(unsigned count);
void apic_idt_init(const int reset);

static void ioapic_enable_pin(vir_bytes ioapic_addr, int pin)
{
	u32_t lo = ioapic_read(ioapic_addr, IOAPIC_REDIR_TABLE + pin * 2);

	lo &= ~APIC_ICR_INT_MASK;
	ioapic_write(ioapic_addr, IOAPIC_REDIR_TABLE + pin * 2, lo);
}

static void ioapic_disable_pin(vir_bytes ioapic_addr, int pin)
{
	u32_t lo = ioapic_read(ioapic_addr, IOAPIC_REDIR_TABLE + pin * 2);

	lo |= APIC_ICR_INT_MASK;
	ioapic_write(ioapic_addr, IOAPIC_REDIR_TABLE + pin * 2, lo);
}

static void ioapic_redirt_entry_write(vir_bytes ioapic_addr,
					int entry,
					u32_t hi,
					u32_t lo)
{
	ioapic_write(ioapic_addr, (u8_t) (IOAPIC_REDIR_TABLE + entry * 2 + 1), hi);
	ioapic_write(ioapic_addr, (u8_t) (IOAPIC_REDIR_TABLE + entry * 2), lo);
}

#define apic_read_tmr_vector(vec) \
		lapic_read(LAPIC_TMR + 0x10 * ((vec) >> 5))

#define apic_read_irr_vector(vec) \
		lapic_read(LAPIC_IRR + 0x10 * ((vec) >> 5))

#define apic_read_isr_vector(vec) \
		lapic_read(LAPIC_ISR + 0x10 * ((vec) >> 5))

#define lapic_test_delivery_val(val, vector) ((val) & (1 << ((vector) & 0x1f)))

static void ioapic_eoi_level(struct irq * irq)
{
	reg_t tmr;

	tmr = apic_read_tmr_vector(irq->vector);
	apic_eoi();

	/* 
	 * test if it was a level or edge triggered interrupt. If delivered as
	 * edge exec the workaround for broken chipsets
	 */
	if (!lapic_test_delivery_val(tmr, irq->vector)) {
		int is_masked;
		u32_t lo;
		
		panic("EDGE instead of LEVEL!");

		lo = ioapic_read(irq->ioa->addr,
				IOAPIC_REDIR_TABLE + irq->pin * 2);

		is_masked = lo & APIC_ICR_INT_MASK;

		/* set mask and edge */
		lo |= APIC_ICR_INT_MASK;
		lo &= ~APIC_ICR_TRIGGER;
		ioapic_write(irq->ioa->addr,
				IOAPIC_REDIR_TABLE + irq->pin * 2, lo);

		/* set back to level and restore the mask bit */
		lo = ioapic_read(irq->ioa->addr,
				IOAPIC_REDIR_TABLE + irq->pin * 2);

		lo |= APIC_ICR_TRIGGER;
		if (is_masked)
			lo |= APIC_ICR_INT_MASK;
		else
			lo &= ~APIC_ICR_INT_MASK;
		ioapic_write(irq->ioa->addr,
				IOAPIC_REDIR_TABLE + irq->pin * 2, lo);
	}
}

static void ioapic_eoi_edge(__unused struct irq * irq)
{
	apic_eoi();
}

void ioapic_eoi(int irq)
{
	if (is_msi_irq(irq)) {
		apic_eoi();
		return;
	}
	if (ioapic_enabled) {
		io_apic_irq[irq].eoi(&io_apic_irq[irq]);
	}
	else
		irq_8259_eoi(irq);
}
 
void ioapic_set_id(vir_bytes addr, unsigned int id)
{
	ioapic_write(addr, IOAPIC_ID, id << 24);
}

int ioapic_enable_all(void)
{
	i8259_disable();

	if (apic_imcrp) {
		/* Select IMCR and disconnect 8259s. */
		outb(0x22, 0x70);
		outb(0x23, 0x01);
	}

	return ioapic_enabled = 1;
}

/* disables a single IO APIC */
static void ioapic_disable(struct io_apic * ioapic)
{
	unsigned p;
	
	for (p = 0; p < io_apic->pins; p++) {
		u32_t low_32, hi_32;
		low_32 = ioapic_read(ioapic->addr,
				(uint8_t) (IOAPIC_REDIR_TABLE + p * 2));
		hi_32 = ioapic_read(ioapic->addr,
				(uint8_t) (IOAPIC_REDIR_TABLE + p * 2 + 1));

		if (!(low_32 & APIC_ICR_INT_MASK)) {
			low_32 |= APIC_ICR_INT_MASK;
			ioapic_write(ioapic->addr,
				(uint8_t) (IOAPIC_REDIR_TABLE + p * 2 + 1), hi_32);
			ioapic_write(ioapic->addr,
				(uint8_t) (IOAPIC_REDIR_TABLE + p * 2), low_32);
		}
	}
}

/* disables all IO APICs */
void ioapic_disable_all(void)
{
	unsigned ioa;
	if (!ioapic_enabled)
		return;

	for (ioa = 0 ; ioa < nioapics; ioa++) 
		ioapic_disable(&io_apic[ioa]);

	ioapic_enabled = 0; /* io apic, disabled */

	/* Enable 8259 - write 0x00 in OCW1 master and slave.  */
	if (apic_imcrp) {
		outb(0x22, 0x70);
		outb(0x23, 0x00);
	}

	lapic_microsec_sleep(200); /* to enable APIC to switch to PIC */

	apic_idt_init(TRUE); /* reset */
	idt_reload();
}

static void ioapic_disable_irq(unsigned irq)
{
	if(!(io_apic_irq[irq].ioa)) {
		printf("ioapic_disable_irq: no ioa set for irq %d!\n", irq);
		return;
	}

	assert(io_apic_irq[irq].ioa);

	ioapic_disable_pin(io_apic_irq[irq].ioa->addr, io_apic_irq[irq].pin);
	io_apic_irq[irq].state |= IOAPIC_IRQ_STATE_MASKED;
}

static void ioapic_enable_irq(unsigned irq)
{
	if(!(io_apic_irq[irq].ioa)) {
		printf("ioapic_enable_irq: no ioa set for irq %d!\n", irq);
		return;
	}

	assert(io_apic_irq[irq].ioa);

	ioapic_enable_pin(io_apic_irq[irq].ioa->addr, io_apic_irq[irq].pin);
	io_apic_irq[irq].state &= ~IOAPIC_IRQ_STATE_MASKED;
}

/* Send the interrupt of a vector again to this CPU. */
static void msi_resend(unsigned vector)
{
	while (!x2apic_mode && (lapic_read_icr1() & APIC_ICR_DELIVERY_PENDING))
		arch_pause();
	lapic_write_icr(0, APIC_ICR_DEST_SELF | vector);
}

static void msi_unmask(unsigned irq)
{
	struct msi_irq *m = msi_of_irq(irq);

	m->masked = FALSE;
	if (m->pending) {
		m->pending = FALSE;
		msi_resend(LAPIC_VECTOR(irq));
	}
}

void ioapic_unmask_irq(unsigned irq)
{
	if (is_msi_irq(irq))
		msi_unmask(irq);
	else if (ioapic_enabled)
		ioapic_enable_irq(irq);
	else
		/* FIXME unlikely */
		irq_8259_unmask(irq);
}

void ioapic_mask_irq(unsigned irq)
{
	if (is_msi_irq(irq))
		msi_of_irq(irq)->masked = TRUE;
	else if (ioapic_enabled)
		ioapic_disable_irq(irq);
	else
		/* FIXME unlikely */
		irq_8259_mask(irq);
}

unsigned int apicid(void)
{
	/* The x2APIC mode has a 32-bit ID; the xAPIC mode has 8 bits on top. */
	if (x2apic_mode)
		return lapic_read(LAPIC_ID);
	return lapic_read(LAPIC_ID) >> 24;
}

/*
 * Write an interrupt command for the local APIC with the ID 'apicid' (the ID
 * is not used if the command has a destination shorthand). In the x2APIC
 * mode, one write of the 64-bit ICR sends the command. In the xAPIC mode,
 * the write of the low half sends the command, thus write the high half
 * first.
 */
void lapic_write_icr(unsigned apicid, u32_t command)
{
	if (x2apic_mode) {
		ia32_msr_write(X2APIC_MSR_ICR, apicid, command);
		return;
	}
	lapic_write(LAPIC_ICR2, apicid << 24);
	lapic_write(LAPIC_ICR1, command);
}

/*
 * Measure the clock of the local APIC timer against the TSC. Both count in
 * real time also when the host of a virtual machine does not run the
 * virtual CPU, thus the function polls the two counters and does not use
 * interrupts. A read of the timer can take some microseconds (an exit to
 * the hypervisor), thus each end of the measurement takes the reading of
 * some readings that has the shortest time between the two TSC readings
 * around it.
 */
#define LAPIC_CALIB_MS		50	/* the length of a measurement */
#define LAPIC_READINGS		8	/* readings at each end */

static void lapic_tsc_pair(u64_t *tsc, u32_t *count)
{
	u64_t before, after, best = 0;
	u32_t value;
	int i;

	for (i = 0; i < LAPIC_READINGS; i++) {
		read_tsc_64(&before);
		value = lapic_read(LAPIC_TIMER_CCR);
		read_tsc_64(&after);
		if (i == 0 || after - before < best) {
			best = after - before;
			*tsc = before + best / 2;
			*count = value;
		}
	}
}

static void apic_calibrate_clocks(unsigned cpu)
{
	u32_t lvtt, count0, count1;
	u64_t tsc0, tsc1, tsc, cpu_freq;

	BOOT_VERBOSE(printf("Calibrating clock\n"));
	cpu_freq = tsc_frequency();
	cpu_set_freq(cpuid, cpu_freq);
	cpu_info[cpuid].freq = (unsigned long)(cpu_freq / 1000000);
	BOOT_VERBOSE(cpu_print_freq(cpuid));

	/* Divide by 1, the interrupt masked, and the largest count: the
	 * timer does not reach 0 during the measurement.
	 */
	lapic_write(LAPIC_TIMER_DCR, APIC_TDCR_1);
	lvtt = lapic_read(LAPIC_LVTTR);
	lapic_write(LAPIC_LVTTR, lvtt | APIC_LVTT_MASK);
	lapic_timer_one_shot_set[cpuid] = 0;

	lapic_write(LAPIC_TIMER_ICR, 0xffffffff);
	lapic_tsc_pair(&tsc0, &count0);
	do {
		read_tsc_64(&tsc);
	} while (tsc - tsc0 < cpu_freq / (1000 / LAPIC_CALIB_MS));
	lapic_tsc_pair(&tsc1, &count1);

	lapic_bus_freq[cpuid] = (u32_t) ((u64_t) (count0 - count1) *
		cpu_freq / (tsc1 - tsc0));
	BOOT_VERBOSE(printf("APIC bus freq %u MHz\n",
				lapic_bus_freq[cpuid] / 1000000));
}

/* Start the local APIC timer as a one-shot timer of 'count' timer clocks. */
static void lapic_set_timer_count(const u32_t count)
{
	const unsigned cpu = cpuid;

	if (!lapic_timer_one_shot_set[cpu]) {
		lapic_write(LAPIC_TIMER_DCR, APIC_TDCR_1);
		/* one-shot mode, not masked */
		lapic_write(LAPIC_LVTTR, APIC_TIMER_INT_VECTOR);
		lapic_timer_one_shot_set[cpu] = 1;
	}
	lapic_write(LAPIC_TIMER_ICR, count);
	lapic_timer_armed[cpu] = (count != 0);
	lapic_timer_periodic[cpu] = 0;
}

void lapic_set_timer_one_shot(const u32_t usec)
{
	u64_t count;

	count = (u64_t) usec * (lapic_bus_freq[cpuid] / 1000000) *
	    config_apic_timer_x;
	lapic_set_timer_count(count > UINT32_MAX ? UINT32_MAX : (u32_t) count);
}

void lapic_set_timer_periodic(const unsigned freq)
{
	/* sleep in micro seconds */
	u32_t lvtt;
	u32_t lapic_ticks_per_clock_tick;
	const u8_t cpu = cpuid;

	lapic_ticks_per_clock_tick = (lapic_bus_freq[cpu] / freq) * config_apic_timer_x;

	lvtt = APIC_TDCR_1;
	lapic_write(LAPIC_TIMER_DCR, lvtt);

	/* configure timer as periodic */
	lvtt = APIC_LVTT_TM | APIC_TIMER_INT_VECTOR;
	lapic_write(LAPIC_LVTTR, lvtt);
	lapic_timer_armed[cpu] = 1;	/* a periodic timer does not stop */
	lapic_timer_periodic[cpu] = 1;
	lapic_timer_one_shot_set[cpu] = 0;

	lapic_write(LAPIC_TIMER_ICR, lapic_ticks_per_clock_tick);
}

/*
 * Stop the local APIC timer while the CPU is idle. Keep the count that is
 * left, so that the next tick comes after the full tick time of work on
 * this CPU. A process that runs for less than one tick at a time and then
 * waits must still get the tick.
 */
void lapic_stop_timer(void)
{
	const unsigned cpu = cpuid;

	if (!lapic_timer_armed[cpu]) {
		/* The timer does not run: no register access is necessary. */
		lapic_timer_left[cpu] = 0;
		return;
	}
	lapic_timer_left[cpu] = lapic_read(LAPIC_TIMER_CCR);
	/*
	 * A write of 0 to the initial count stops the timer in both modes. If
	 * the timer expired before the write, its interrupt comes later; the
	 * handler then finds no running timer, which is correct.
	 */
	lapic_write(LAPIC_TIMER_ICR, 0);
	lapic_timer_armed[cpu] = 0;
}

/*
 * Stop the timer and forget the rest of its count: lapic_restart_timer()
 * then starts a new tick. lapic_stop_timer() keeps the rest of the count,
 * which needs a read of the count register.
 */
void lapic_cancel_timer(void)
{
	const unsigned cpu = cpuid;

	if (lapic_timer_armed[cpu])
		lapic_write(LAPIC_TIMER_ICR, 0);
	lapic_timer_armed[cpu] = 0;
	lapic_timer_left[cpu] = 0;
}

/* The timer interrupt came: a one-shot timer does not run now. */
void lapic_timer_expired(void)
{
	if (!lapic_timer_periodic[cpuid])
		lapic_timer_armed[cpuid] = 0;
}

/* Start the timer again if it expired or if the CPU stopped it. */
void lapic_restart_timer(void)
{
	const unsigned cpu = cpuid;

	if (lapic_timer_armed[cpu])
		return;
	if (lapic_timer_left[cpu] != 0) {
		lapic_set_timer_count(lapic_timer_left[cpu]);
		lapic_timer_left[cpu] = 0;
	} else
		lapic_set_timer_one_shot(1000000/system_hz);
}

void lapic_microsec_sleep(unsigned count)
{
	lapic_set_timer_one_shot(count);
	while (lapic_read(LAPIC_TIMER_CCR))
		arch_pause();
	lapic_timer_armed[cpuid] = 0;
}

static  u32_t lapic_errstatus(void)
{
	lapic_write(LAPIC_ESR, 0);
	return lapic_read(LAPIC_ESR);
}

#ifdef CONFIG_SMP
static int lapic_disable_in_msr(void)
{
	u32_t msr_hi, msr_lo;

	ia32_msr_read(IA32_APIC_BASE, &msr_hi, &msr_lo);

	/* The x2APIC mode must end together with the enable bit. */
	msr_lo &= ~((1 << IA32_APIC_BASE_ENABLE_BIT) |
	    (1 << IA32_APIC_BASE_X2APIC_BIT));
	ia32_msr_write(IA32_APIC_BASE, msr_hi, msr_lo);

	return 1;
}
#endif /* CONFIG_SMP */

void lapic_disable(void)
{
	/* Disable current APIC and close interrupts from PIC */
	u32_t val;

	if (!lapic_addr)
		return;
	
#ifdef CONFIG_SMP
	if (cpu_is_bsp(cpuid) && !apic_imcrp)
#endif
	{
		/* leave it enabled if imcr is not set */
		val = lapic_read(LAPIC_LINT0);
		val &= ~(APIC_ICR_DM_MASK|APIC_ICR_INT_MASK);
		val |= APIC_ICR_DM_EXTINT; /* ExtINT at LINT0 */
		lapic_write (LAPIC_LINT0, val);
		return;
	}

#ifdef CONFIG_SMP
	val = lapic_read(LAPIC_LINT0) & 0xFFFE58FF;
	val |= APIC_ICR_INT_MASK;
	lapic_write (LAPIC_LINT0, val);

	val = lapic_read(LAPIC_LINT1) & 0xFFFE58FF;
	val |= APIC_ICR_INT_MASK;
	lapic_write (LAPIC_LINT1, val);

	val = lapic_read(LAPIC_SIVR) & 0xFFFFFF00;
	val &= ~APIC_ENABLE;
	lapic_write(LAPIC_SIVR, val);

	lapic_disable_in_msr();
#endif /* CONFIG_SMP */
}

static int lapic_enable_in_msr(void)
{
	u32_t msr_hi, msr_lo;

	ia32_msr_read(IA32_APIC_BASE, &msr_hi, &msr_lo);

#if 0
	u32_t addr;
	/*FIXME this is a problem on AP */
	/*
	 * FIXME if the location is different (unlikely) then the one we expect,
	 * update it
	 */
	addr = (msr_lo >> 12) | ((msr_hi & 0xf) << 20);
	if (addr != (lapic_addr >> 12)) {
		if (msr_hi & 0xf) {
			printf("ERROR : APIC address needs more then 32 bits\n");
			return 0;
		}
		lapic_addr = msr_lo & ~((1 << 12) - 1);
	}
#endif

	msr_lo |= (1 << IA32_APIC_BASE_ENABLE_BIT);
	ia32_msr_write(IA32_APIC_BASE, msr_hi, msr_lo);

	/*
	 * The x2APIC mode starts from the xAPIC mode: set the x2APIC bit after
	 * the enable bit. The BSP selects the mode for all CPUs.
	 */
	if (cpu_is_bsp(cpuid))
		x2apic_mode = !config_no_x2apic && _cpufeature(_CPUF_I386_X2APIC);
	if (x2apic_mode) {
		msr_lo |= (1 << IA32_APIC_BASE_X2APIC_BIT);
		ia32_msr_write(IA32_APIC_BASE, msr_hi, msr_lo);
	}

	return 1;
}

int lapic_enable(unsigned cpu)
{
	u32_t val, nlvt;

	if (!lapic_addr)
		return 0;

	cpu_has_tsc = _cpufeature(_CPUF_I386_TSC);
	if (!cpu_has_tsc) {
		printf("CPU lacks timestamp counter, "
			"cannot calibrate LAPIC timer\n");
		return 0;
	}

	if (!lapic_enable_in_msr())
		return 0;

	/* set the highest priority for ever */
	lapic_write(LAPIC_TPR, 0x0);

	lapic_eoi_addr = LAPIC_EOI;
	/* clear error state register. */
	val = lapic_errstatus ();

	/* Enable Local APIC and set the spurious vector to 0xff. */
	val = lapic_read(LAPIC_SIVR);
	val |= APIC_ENABLE | APIC_SPURIOUS_INT_VECTOR;
	val &= ~APIC_FOCUS_DISABLED;
	lapic_write(LAPIC_SIVR, val);
	(void) lapic_read(LAPIC_SIVR);

	apic_eoi();

	/*
	 * Program the logical destination (flat mode). The x2APIC mode has no
	 * DFR, and its LDR is read-only. The kernel uses physical destinations
	 * only.
	 */
	if (!x2apic_mode) {
		val = lapic_read(LAPIC_LDR) & ~0xFF000000;
		val |= (cpu & 0xFF) << 24;
		lapic_write(LAPIC_LDR, val);

		val = lapic_read(LAPIC_DFR) | 0xF0000000;
		lapic_write (LAPIC_DFR, val);
	}

	val = lapic_read (LAPIC_LVTER) & 0xFFFFFF00;
	lapic_write (LAPIC_LVTER, val);

	nlvt = (lapic_read(LAPIC_VERSION)>>16) & 0xFF;

	if(nlvt >= 4) {
		val = lapic_read(LAPIC_LVTTMR);
		lapic_write(LAPIC_LVTTMR, val | APIC_ICR_INT_MASK);
	}

	if(nlvt >= 5) {
		val = lapic_read(LAPIC_LVTPCR);
		lapic_write(LAPIC_LVTPCR, val | APIC_ICR_INT_MASK);
	}

	/* setup TPR to allow all interrupts. */
	val = lapic_read (LAPIC_TPR);
	/* accept all interrupts */
	lapic_write (LAPIC_TPR, val & ~0xFF);

	(void) lapic_read (LAPIC_SIVR);
	apic_eoi();

#ifdef CONFIG_SMP
	if (!cpu_is_bsp(cpu)) {
		/*
		 * The CPUs share the clock of the local APIC timers and the rate
		 * of the time stamp counters, so use the values that the BSP
		 * measured.
		 */
		lapic_bus_freq[cpu] = lapic_bus_freq[bsp_cpu_id];
		cpu_set_freq(cpu, cpu_get_freq(bsp_cpu_id));
		cpu_info[cpu].freq = cpu_info[bsp_cpu_id].freq;
		return 1;
	}
#endif
	apic_calibrate_clocks(cpu);
	BOOT_VERBOSE(printf("APIC timer calibrated\n"));

	return 1;
}

void apic_spurios_intr_handler(void)
{
	static unsigned x;

	x++;
	if (x == 1 || (x % 100) == 0)
		printf("WARNING spurious interrupt(s) %d on cpu %d\n", x, cpuid);
}

void apic_error_intr_handler(void)
{
	static unsigned x;

	x++;
	if (x == 1 || (x % 100) == 0)
		printf("WARNING apic error (0x%x) interrupt(s) %d on cpu %d\n",
				lapic_errstatus(), x, cpuid);
}

static struct gate_table_s gate_table_ioapic[] = {
	{ apic_hwint0, LAPIC_VECTOR( 0), INTR_PRIVILEGE },
	{ apic_hwint1, LAPIC_VECTOR( 1), INTR_PRIVILEGE },
	{ apic_hwint2, LAPIC_VECTOR( 2), INTR_PRIVILEGE },
	{ apic_hwint3, LAPIC_VECTOR( 3), INTR_PRIVILEGE },
	{ apic_hwint4, LAPIC_VECTOR( 4), INTR_PRIVILEGE },
	{ apic_hwint5, LAPIC_VECTOR( 5), INTR_PRIVILEGE },
	{ apic_hwint6, LAPIC_VECTOR( 6), INTR_PRIVILEGE },
	{ apic_hwint7, LAPIC_VECTOR( 7), INTR_PRIVILEGE },
	{ apic_hwint8, LAPIC_VECTOR( 8), INTR_PRIVILEGE },
	{ apic_hwint9, LAPIC_VECTOR( 9), INTR_PRIVILEGE },
	{ apic_hwint10, LAPIC_VECTOR(10), INTR_PRIVILEGE },
	{ apic_hwint11, LAPIC_VECTOR(11), INTR_PRIVILEGE },
	{ apic_hwint12, LAPIC_VECTOR(12), INTR_PRIVILEGE },
	{ apic_hwint13, LAPIC_VECTOR(13), INTR_PRIVILEGE },
	{ apic_hwint14, LAPIC_VECTOR(14), INTR_PRIVILEGE },
	{ apic_hwint15, LAPIC_VECTOR(15), INTR_PRIVILEGE },
	{ apic_hwint16, LAPIC_VECTOR(16), INTR_PRIVILEGE },
	{ apic_hwint17, LAPIC_VECTOR(17), INTR_PRIVILEGE },
	{ apic_hwint18, LAPIC_VECTOR(18), INTR_PRIVILEGE },
	{ apic_hwint19, LAPIC_VECTOR(19), INTR_PRIVILEGE },
	{ apic_hwint20, LAPIC_VECTOR(20), INTR_PRIVILEGE },
	{ apic_hwint21, LAPIC_VECTOR(21), INTR_PRIVILEGE },
	{ apic_hwint22, LAPIC_VECTOR(22), INTR_PRIVILEGE },
	{ apic_hwint23, LAPIC_VECTOR(23), INTR_PRIVILEGE },
	{ apic_hwint24, LAPIC_VECTOR(24), INTR_PRIVILEGE },
	{ apic_hwint25, LAPIC_VECTOR(25), INTR_PRIVILEGE },
	{ apic_hwint26, LAPIC_VECTOR(26), INTR_PRIVILEGE },
	{ apic_hwint27, LAPIC_VECTOR(27), INTR_PRIVILEGE },
	{ apic_hwint28, LAPIC_VECTOR(28), INTR_PRIVILEGE },
	{ apic_hwint29, LAPIC_VECTOR(29), INTR_PRIVILEGE },
	{ apic_hwint30, LAPIC_VECTOR(30), INTR_PRIVILEGE },
	{ apic_hwint31, LAPIC_VECTOR(31), INTR_PRIVILEGE },
	{ apic_hwint32, LAPIC_VECTOR(32), INTR_PRIVILEGE },
	{ apic_hwint33, LAPIC_VECTOR(33), INTR_PRIVILEGE },
	{ apic_hwint34, LAPIC_VECTOR(34), INTR_PRIVILEGE },
	{ apic_hwint35, LAPIC_VECTOR(35), INTR_PRIVILEGE },
	{ apic_hwint36, LAPIC_VECTOR(36), INTR_PRIVILEGE },
	{ apic_hwint37, LAPIC_VECTOR(37), INTR_PRIVILEGE },
	{ apic_hwint38, LAPIC_VECTOR(38), INTR_PRIVILEGE },
	{ apic_hwint39, LAPIC_VECTOR(39), INTR_PRIVILEGE },
	{ apic_hwint40, LAPIC_VECTOR(40), INTR_PRIVILEGE },
	{ apic_hwint41, LAPIC_VECTOR(41), INTR_PRIVILEGE },
	{ apic_hwint42, LAPIC_VECTOR(42), INTR_PRIVILEGE },
	{ apic_hwint43, LAPIC_VECTOR(43), INTR_PRIVILEGE },
	{ apic_hwint44, LAPIC_VECTOR(44), INTR_PRIVILEGE },
	{ apic_hwint45, LAPIC_VECTOR(45), INTR_PRIVILEGE },
	{ apic_hwint46, LAPIC_VECTOR(46), INTR_PRIVILEGE },
	{ apic_hwint47, LAPIC_VECTOR(47), INTR_PRIVILEGE },
	{ apic_hwint48, LAPIC_VECTOR(48), INTR_PRIVILEGE },
	{ apic_hwint49, LAPIC_VECTOR(49), INTR_PRIVILEGE },
	{ apic_hwint50, LAPIC_VECTOR(50), INTR_PRIVILEGE },
	{ apic_hwint51, LAPIC_VECTOR(51), INTR_PRIVILEGE },
	{ apic_hwint52, LAPIC_VECTOR(52), INTR_PRIVILEGE },
	{ apic_hwint53, LAPIC_VECTOR(53), INTR_PRIVILEGE },
	{ apic_hwint54, LAPIC_VECTOR(54), INTR_PRIVILEGE },
	{ apic_hwint55, LAPIC_VECTOR(55), INTR_PRIVILEGE },
	{ apic_hwint56, LAPIC_VECTOR(56), INTR_PRIVILEGE },
	{ apic_hwint57, LAPIC_VECTOR(57), INTR_PRIVILEGE },
	{ apic_hwint58, LAPIC_VECTOR(58), INTR_PRIVILEGE },
	{ apic_hwint59, LAPIC_VECTOR(59), INTR_PRIVILEGE },
	{ apic_hwint60, LAPIC_VECTOR(60), INTR_PRIVILEGE },
	{ apic_hwint61, LAPIC_VECTOR(61), INTR_PRIVILEGE },
	{ apic_hwint62, LAPIC_VECTOR(62), INTR_PRIVILEGE },
	{ apic_hwint63, LAPIC_VECTOR(63), INTR_PRIVILEGE },
	{ apic_hwint64, LAPIC_VECTOR(64), INTR_PRIVILEGE },
	{ apic_hwint65, LAPIC_VECTOR(65), INTR_PRIVILEGE },
	{ apic_hwint66, LAPIC_VECTOR(66), INTR_PRIVILEGE },
	{ apic_hwint67, LAPIC_VECTOR(67), INTR_PRIVILEGE },
	{ apic_hwint68, LAPIC_VECTOR(68), INTR_PRIVILEGE },
	{ apic_hwint69, LAPIC_VECTOR(69), INTR_PRIVILEGE },
	{ apic_hwint70, LAPIC_VECTOR(70), INTR_PRIVILEGE },
	{ apic_hwint71, LAPIC_VECTOR(71), INTR_PRIVILEGE },
	{ apic_hwint72, LAPIC_VECTOR(72), INTR_PRIVILEGE },
	{ apic_hwint73, LAPIC_VECTOR(73), INTR_PRIVILEGE },
	{ apic_hwint74, LAPIC_VECTOR(74), INTR_PRIVILEGE },
	{ apic_hwint75, LAPIC_VECTOR(75), INTR_PRIVILEGE },
	{ apic_hwint76, LAPIC_VECTOR(76), INTR_PRIVILEGE },
	{ apic_hwint77, LAPIC_VECTOR(77), INTR_PRIVILEGE },
	{ apic_hwint78, LAPIC_VECTOR(78), INTR_PRIVILEGE },
	{ apic_hwint79, LAPIC_VECTOR(79), INTR_PRIVILEGE },
	{ apic_hwint80, LAPIC_VECTOR(80), INTR_PRIVILEGE },
	{ apic_hwint81, LAPIC_VECTOR(81), INTR_PRIVILEGE },
	{ apic_hwint82, LAPIC_VECTOR(82), INTR_PRIVILEGE },
	{ apic_hwint83, LAPIC_VECTOR(83), INTR_PRIVILEGE },
	{ apic_hwint84, LAPIC_VECTOR(84), INTR_PRIVILEGE },
	{ apic_hwint85, LAPIC_VECTOR(85), INTR_PRIVILEGE },
	{ apic_hwint86, LAPIC_VECTOR(86), INTR_PRIVILEGE },
	{ apic_hwint87, LAPIC_VECTOR(87), INTR_PRIVILEGE },
	{ apic_hwint88, LAPIC_VECTOR(88), INTR_PRIVILEGE },
	{ apic_hwint89, LAPIC_VECTOR(89), INTR_PRIVILEGE },
	{ apic_hwint90, LAPIC_VECTOR(90), INTR_PRIVILEGE },
	{ apic_hwint91, LAPIC_VECTOR(91), INTR_PRIVILEGE },
	{ apic_hwint92, LAPIC_VECTOR(92), INTR_PRIVILEGE },
	{ apic_hwint93, LAPIC_VECTOR(93), INTR_PRIVILEGE },
	{ apic_hwint94, LAPIC_VECTOR(94), INTR_PRIVILEGE },
	{ apic_hwint95, LAPIC_VECTOR(95), INTR_PRIVILEGE },
	{ apic_spurios_intr, APIC_SPURIOUS_INT_VECTOR, INTR_PRIVILEGE },
	{ apic_error_intr, APIC_ERROR_INT_VECTOR, INTR_PRIVILEGE },
	{ NULL, 0, 0}
};

static struct gate_table_s gate_table_common[] = {
	{ ipc_entry_softint_orig, IPC_VECTOR_ORIG, USER_PRIVILEGE },
	{ kernel_call_entry_orig, KERN_CALL_VECTOR_ORIG, USER_PRIVILEGE },
	{ ipc_entry_softint_um, IPC_VECTOR_UM, USER_PRIVILEGE },
	{ kernel_call_entry_um, KERN_CALL_VECTOR_UM, USER_PRIVILEGE },
	{ NULL, 0, 0}
};

#ifdef CONFIG_SMP
static struct gate_table_s gate_table_smp[] = {
	{ apic_ipi_sched_intr, APIC_SMP_SCHED_PROC_VECTOR, INTR_PRIVILEGE },
	{ apic_ipi_halt_intr,  APIC_SMP_CPU_HALT_VECTOR, INTR_PRIVILEGE },
	{ NULL, 0, 0}
};
#endif

#ifdef APIC_DEBUG
/*
 * Set the dummy handler of apic_asm.S for each vector after the reserved
 * vectors. The handlers have a fixed size: handler N is at
 * lapic_intr_dummy_handles_start + N * LAPIC_INTR_DUMMY_HANDLER_SIZE. The
 * IDT has 256 gates; a gate after it would write over the IDT descriptor.
 */
static void lapic_set_dummy_handlers(void)
{
	char * handler;
	int vect;

	assert(&lapic_intr_dummy_handles_end - &lapic_intr_dummy_handles_start ==
		256 * LAPIC_INTR_DUMMY_HANDLER_SIZE);

	for (vect = 32; vect < 256; vect++) { /* skip the reserved vectors */
		handler = &lapic_intr_dummy_handles_start +
			vect * LAPIC_INTR_DUMMY_HANDLER_SIZE;
		int_gate_idt(vect, (vir_bytes) handler,
				PRESENT | INT_GATE_TYPE |
				(INTR_PRIVILEGE << DPL_SHIFT));
	}
}
#endif

/* Build descriptors for interrupt gates in IDT. */
void apic_idt_init(const int reset)
{
	u32_t val;

	/* Set up idt tables for smp mode.
	 */
	int is_bsp;

	if (reset) {
		idt_copy_vectors_pic();
		idt_copy_vectors(gate_table_common);
		return;
	}

	is_bsp = is_boot_apic(apicid());

#ifdef APIC_DEBUG
	if (is_bsp)
		printf("APIC debugging is enabled\n");
	lapic_set_dummy_handlers();
#endif

	/* Build descriptors for interrupt gates in IDT. */
	if (ioapic_enabled)
		idt_copy_vectors(gate_table_ioapic);
	else
		idt_copy_vectors_pic();

	idt_copy_vectors(gate_table_common);

#ifdef CONFIG_SMP
	idt_copy_vectors(gate_table_smp);
#endif

	/* Setup error interrupt vector */
	val = lapic_read(LAPIC_LVTER);
	val |= APIC_ERROR_INT_VECTOR;
	val &= ~ APIC_ICR_INT_MASK;
	lapic_write(LAPIC_LVTER, val);
	(void) lapic_read(LAPIC_LVTER);

	/* configure the timer interupt handler */
	if (is_bsp) {
		BOOT_VERBOSE(printf("Initiating APIC timer handler\n"));
		/* register the timer interrupt handler for this CPU */
		int_gate_idt(APIC_TIMER_INT_VECTOR, (vir_bytes) lapic_timer_int_handler,
				PRESENT | INT_GATE_TYPE | (INTR_PRIVILEGE << DPL_SHIFT));
	}

}

static int acpi_get_ioapics(struct io_apic * ioa, unsigned * nioa, unsigned max)
{
	unsigned n = 0;
	struct acpi_madt_ioapic * acpi_ioa;

	while (n < max) {
		acpi_ioa = acpi_get_ioapic_next();
		if (acpi_ioa == NULL)
			break;

		assert(acpi_ioa->address);

		ioa[n].id = acpi_ioa->id;
		ioa[n].paddr = (phys_bytes) acpi_ioa->address;
		ioa[n].addr = APIC_KADDR(ioa[n].paddr);
		ioa[n].gsi_base = acpi_ioa->global_int_base;
		ioa[n].pins = ((ioapic_read(ioa[n].addr,
				IOAPIC_VERSION) & 0xff0000) >> 16)+1;
		printf("IO APIC idx %d id %d addr 0x%lx paddr 0x%lx pins %d\n",
				n, acpi_ioa->id, ioa[n].addr, ioa[n].paddr,
				ioa[n].pins);
		n++;
	}

	*nioa = n;
	return n;
}

int detect_ioapics(void)
{
	int status;

	if (machine.acpi_rsdp) {
		status = acpi_get_ioapics(io_apic, &nioapics, MAX_NR_IOAPICS);
	} else {
		status = 0;
	}
	if (!status) {
		/* try something different like MPS */
	}

	return status;
}

#ifdef CONFIG_SMP

void apic_send_ipi(unsigned vector, unsigned cpu, int type)
{
	/*
	 * Each access to a local APIC register is slow in a virtual machine
	 * (an exit to the hypervisor). Thus write complete values, and do not
	 * read the registers first: the other fields of a fixed IPI are 0
	 * (physical destination, edge trigger). The destination register
	 * matters only when the command has no shorthand.
	 */
	if (ncpus == 1)
		/* no need of sending an IPI */
		return;

	/*
	 * The write of an x2APIC register is not a memory barrier: the IPI could
	 * come before the other CPU sees the stores that it is about.
	 */
	__sync_synchronize();

	/* The x2APIC mode has no delivery status: the write sends the IPI. */
	while (!x2apic_mode && (lapic_read_icr1() & APIC_ICR_DELIVERY_PENDING))
		arch_pause();

	switch (type) {
		case APIC_IPI_DEST:
			if (!cpu_is_ready(cpu))
				return;
			lapic_write_icr(cpuid2apicid[cpu], APIC_ICR_DEST_FIELD | vector);
			break;
		case APIC_IPI_SELF:
			lapic_write_icr(0, APIC_ICR_DEST_SELF | vector);
			break;
		case APIC_IPI_TO_ALL_BUT_SELF:
			lapic_write_icr(0, APIC_ICR_DEST_ALL_BUT_SELF | vector);
			break;
		case APIC_IPI_TO_ALL:
			lapic_write_icr(0, APIC_ICR_DEST_ALL | vector);
			break;
		default:
			printf("WARNING : unknown send ipi type request\n");
	}
}

int apic_send_startup_ipi(unsigned cpu, phys_bytes trampoline)
{
	int timeout;
	u32_t errstatus = 0;
	int i;

	/* INIT-SIPI-SIPI sequence */

	for (i = 0; i < 2; i++) {
		u32_t val;
		
		/* clear err status */
		lapic_errstatus();

		/* send SIPI */
		val = APIC_ICR_LEVEL_ASSERT | APIC_ICR_DM_STARTUP;
		val |= (((u32_t)trampoline >> 12)&0xff);
		lapic_write_icr(cpuid2apicid[cpu], val);

		timeout = 1000;

		/* wait for 200 micro-seconds*/
		lapic_microsec_sleep (200);
		errstatus = 0;

		while ((lapic_read(LAPIC_ICR1) & APIC_ICR_DELIVERY_PENDING) &&
				!errstatus) {
			errstatus = lapic_errstatus();
			timeout--;
			if (!timeout) break;
		}

		/* skip this one and continue with another cpu */
		if (errstatus)
			return -1;
	}

	return 0;
}

/*
 * Set the warm reset vector of the BIOS (offset and segment at 0x467) to
 * the trampoline. On x86_64, phys_copy() copies between kernel addresses;
 * on i386, between physical addresses.
 */
static void set_warm_reset_vector(phys_bytes trampoline)
{
	u16_t vector[2];

	vector[0] = (u16_t) (trampoline & 0xF);
	vector[1] = (u16_t) (trampoline >> 4);
#ifdef __x86_64__
	phys_copy((vir_bytes) vector, APIC_KADDR(0x467), sizeof(vector));
#else
	phys_copy(vir2phys(vector), 0x467, sizeof(vector));
#endif
}

int apic_send_init_ipi(unsigned cpu, phys_bytes trampoline)
{
	u32_t errstatus = 0;
	int timeout;

	set_warm_reset_vector(trampoline);

	/* set shutdown code */
	outb (RTC_INDEX, 0xF);
	outb (RTC_IO, 0xA);

	/* clear error state register. */
	(void) lapic_errstatus();

	/* assert INIT IPI , No Shorthand, destination mode : physical */
	lapic_write_icr(cpuid2apicid[cpu],
	    APIC_ICR_DM_INIT | APIC_ICR_TM_LEVEL | APIC_ICR_LEVEL_ASSERT);

	timeout = 1000;

	/* sleep for 200 micro-seconds */
	lapic_microsec_sleep(200);

	errstatus = 0;

	while ((lapic_read(LAPIC_ICR1) & APIC_ICR_DELIVERY_PENDING) && !errstatus) {
		errstatus = lapic_errstatus();
		timeout--;
		if (!timeout) break;
	}

	if (errstatus) 
		return -1; /* to continue with a new processor */

	/* clear error state register. */
	lapic_errstatus();

	/*
	 * Deassert the INIT IPI: delivery mode INIT, level trigger, level
	 * deassert, to the same CPU. The delivery mode must be INIT: with the
	 * delivery mode Fixed, the IPI puts the illegal vector 0 in the IRR of
	 * the local APIC.
	 */
	lapic_write_icr(cpuid2apicid[cpu], APIC_ICR_DM_INIT | APIC_ICR_TM_LEVEL);

	timeout = 1000;
	errstatus = 0;

	/* sleep for 200 micro-seconds */
	lapic_microsec_sleep(200);

	while ((lapic_read(LAPIC_ICR1)&APIC_ICR_DELIVERY_PENDING) && !errstatus) {
		errstatus = lapic_errstatus();
		timeout--;
		if(!timeout) break;
	}

	if (errstatus) 
		return -1; /* with the new processor */

	/* clear error state register.  */
	(void) lapic_errstatus();

	/* wait 10ms */
	lapic_microsec_sleep (10000);

	return 0;
}
#endif

#ifndef CONFIG_SMP
int apic_single_cpu_init(void)
{
	if (!cpu_feature_apic_on_chip())
		return 0;

	lapic_addr = APIC_KADDR(LOCAL_APIC_DEF_ADDR);
	ioapic_enabled = 0;

	if (!lapic_enable(0)) {
		lapic_addr = 0x0;
		return 0;
	}

	bsp_lapic_id = apicid();
	printf("Boot cpu apic id %d\n", bsp_lapic_id);

	acpi_init();

	if (!detect_ioapics()) {
		lapic_disable();
		lapic_addr = 0x0;
		return 0;
	}

	ioapic_enable_all();

	if (ioapic_enabled)
		machine.apic_enabled = 1;

	apic_idt_init(0); /* Not a reset ! */
	idt_reload();
	return 1;
}
#endif

/*
 * Get the trigger mode and the polarity of an I/O APIC input. The inputs
 * 0 to 15 are the ISA IRQs: edge triggered and active high, unless the ACPI
 * MADT overrides them (a PCI interrupt link that uses an ISA IRQ is level
 * triggered). The other inputs are PCI interrupts: level triggered and
 * active low.
 */
static void get_irq_mode(unsigned irq, int *level, int *active_low)
{
	if (irq < 16)
		acpi_get_isa_irq_mode(irq, level, active_low);
	else
		*level = *active_low = 1;
}

static eoi_method_t set_eoi_method(unsigned irq)
{
	int level, active_low;

	get_irq_mode(irq, &level, &active_low);
	return level ? ioapic_eoi_level : ioapic_eoi_edge;
}

void set_irq_redir_low(unsigned irq, u32_t * low)
{
	int level, active_low;
	u32_t val;

	get_irq_mode(irq, &level, &active_low);

	val = io_apic_irq[irq].vector;
	if (level)
		val |= APIC_ICR_TRIGGER;
	if (active_low)
		val |= APIC_ICR_INT_POLARITY;

	*low = val;
}

void ioapic_set_irq(unsigned irq)
{
	unsigned ioa;

	assert(irq < NR_IRQ_VECTORS);

	/* An MSI has no pin: msi_alloc() set it up. */
	if (is_msi_irq(irq))
		return;

	/* shared irq, already set */
	if (io_apic_irq[irq].ioa && io_apic_irq[irq].eoi)
		return;
	
	assert(!io_apic_irq[irq].ioa || !io_apic_irq[irq].eoi);

	for (ioa = 0; ioa < nioapics; ioa++) {
		if (io_apic[ioa].gsi_base <= irq &&
				io_apic[ioa].gsi_base +
				io_apic[ioa].pins > irq) {
			u32_t hi_32, low_32;

			io_apic_irq[irq].ioa = &io_apic[ioa];
			io_apic_irq[irq].pin = irq - io_apic[ioa].gsi_base;
			io_apic_irq[irq].eoi = set_eoi_method(irq);
			io_apic_irq[irq].vector = LAPIC_VECTOR(irq);

			set_irq_redir_low(irq, &low_32);
			/*
			 * route the interrupts to the bsp by default
			 */
			hi_32 = bsp_lapic_id << 24;
			ioapic_redirt_entry_write(io_apic[ioa].addr,
					io_apic_irq[irq].pin, hi_32, low_32);
		}
	}
}

void ioapic_unset_irq(unsigned irq)
{
	assert(irq < NR_IRQ_VECTORS);

	if (is_msi_irq(irq)) {
		msi_of_irq(irq)->masked = TRUE;
		return;
	}

	ioapic_disable_irq(irq);
	io_apic_irq[irq].ioa = NULL;
	io_apic_irq[irq].eoi = NULL;
}

void ioapic_reset_pic(void)
{       
	apic_idt_init(TRUE); /* reset */
	idt_reload();

	/* Enable 8259 - write 0x00 in OCW1
	 * master and slave.  */
		outb(0x22, 0x70);
		outb(0x23, 0x00);
}

static void irq_lapic_status(int irq)
{
	u32_t lo;
	reg_t tmr, irr, isr;
	int vector;
	struct irq * intr;

	intr = &io_apic_irq[irq];
	
	if (!intr->ioa)
		return;

	vector = LAPIC_VECTOR(irq);
	tmr =  apic_read_tmr_vector(vector);
	irr =  apic_read_irr_vector(vector);
	isr =  apic_read_isr_vector(vector);


	if (lapic_test_delivery_val(isr, vector)) {
		printf("IRQ %d vec %d trigger %s irr %d isr %d\n",
				irq, vector,
				lapic_test_delivery_val(tmr, vector) ?
				"level" : "edge",
				lapic_test_delivery_val(irr, vector) ? 1 : 0,
				lapic_test_delivery_val(isr, vector) ? 1 : 0);
	} else {
		printf("IRQ %d vec %d irr %d\n",
				irq, vector,
				lapic_test_delivery_val(irr, vector) ? 1 : 0);
	}
	
	lo = ioapic_read(intr->ioa->addr,
			IOAPIC_REDIR_TABLE + intr->pin * 2);
	printf("\tpin %2d vec 0x%02x ioa %d redir_lo 0x%08x %s\n",
			intr->pin,
			intr->vector,
			intr->ioa->id,
			lo,
			intr->state & IOAPIC_IRQ_STATE_MASKED ?
			"masked" : "unmasked");
}

void dump_apic_irq_state(void)
{
	int irq;

	printf("--- IRQs state dump ---\n");
	for (irq = 0; irq < NR_IRQ_VECTORS; irq++) {
		irq_lapic_status(irq);
	}
	printf("--- all ---\n");
}

/*
 * Allocate an IRQ for an MSI of a device of process 'owner'. Return the IRQ,
 * and the address and the data that the device must write for the MSI: a
 * fixed delivery of the vector of the IRQ to the boot CPU, edge triggered.
 */
int msi_alloc(endpoint_t owner, int *irq, u32_t *addr, u32_t *data)
{
	int i;

	if (!ioapic_enabled || bsp_lapic_id > MSI_DEST_MAX)
		return ENOSYS;

	for (i = 0; i < NR_MSI_IRQS; i++)
		if (!msi_irq[i].used)
			break;
	if (i == NR_MSI_IRQS)
		return ENOSPC;

	msi_irq[i].used = TRUE;
	msi_irq[i].owner = owner;
	msi_irq[i].masked = TRUE;
	msi_irq[i].pending = FALSE;

	*irq = MSI_IRQ_BASE + i;
	*addr = MSI_ADDR_BASE | ((u32_t) bsp_lapic_id << MSI_ADDR_DEST_SHIFT);
	*data = LAPIC_VECTOR(*irq);
	return OK;
}

/* Release an IRQ of msi_alloc(). */
int msi_free(endpoint_t owner, int irq)
{
	struct msi_irq *m;

	if (!is_msi_irq(irq))
		return EINVAL;
	m = msi_of_irq(irq);
	if (!m->used || m->owner != owner)
		return EPERM;

	m->used = FALSE;
	m->masked = TRUE;
	m->pending = FALSE;
	return OK;
}

/* Release all IRQs of msi_alloc() that process 'owner' has. */
void msi_free_all(endpoint_t owner)
{
	int i;

	for (i = 0; i < NR_MSI_IRQS; i++)
		if (msi_irq[i].used && msi_irq[i].owner == owner)
			(void) msi_free(owner, MSI_IRQ_BASE + i);
}

/*
 * The handler of the vector of an MSI. An MSI that comes while its IRQ is
 * masked stays pending until msi_unmask().
 */
void msi_irq_handle(int irq)
{
	struct msi_irq *m = msi_of_irq(irq);

	if (m->masked) {
		m->pending = TRUE;
		apic_eoi();
		return;
	}
	irq_handle(irq);
}
