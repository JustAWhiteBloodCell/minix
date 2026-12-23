#include <assert.h>

#include "smp.h"
#include "interrupt.h"
#include "clock.h"

unsigned ncpus;
unsigned ht_per_core;
unsigned bsp_cpu_id;

struct cpu cpus[CONFIG_MAX_CPUS];

/* info passed to another cpu along with a sched ipi */
struct sched_ipi_data {
	volatile u32_t		flags;
	struct proc * volatile	data;	/* the process of the request */
};

static struct sched_ipi_data  sched_ipi_data[CONFIG_MAX_CPUS];

#define SCHED_IPI_STOP_PROC	1
#define SCHED_IPI_VM_INHIBIT	2
#define SCHED_IPI_SAVE_CTX	4
#define SCHED_IPI_LEAVE		8	/* only leave the process */

static volatile unsigned ap_cpus_booted;

/*
 * The process whose page table the APs load to finish booting. It is set when
 * the BSP has enabled paging; until then it is NULL.
 */
static struct proc * volatile ap_page_table;

SPINLOCK_DEFINE(big_kernel_lock)
SPINLOCK_DEFINE(boot_lock)

/* ipi_pending has one bit for each CPU. */
#if CONFIG_MAX_CPUS > 32
#error "ipi_pending needs one bit for each CPU"
#endif

static void send_pending_ipis(void);

/* The number of the CPU that holds the big kernel lock plus one, or 0. */
static volatile unsigned bkl_holder;

/*
 * The big kernel lock is a big-reader lock (docs/ipc-without-bkl.md). A CPU
 * holds it in exclusive mode (bkl_lock()) or in shared mode
 * (bkl_lock_shared()). In exclusive mode no other CPU holds the lock. Many
 * CPUs can hold it in shared mode at the same time.
 *
 * A CPU in shared mode sets its reader flag, which is in a cache line of its
 * own: thus the CPUs in shared mode do not write a common cache line. A CPU
 * that wants exclusive mode takes the spin lock big_kernel_lock, then waits
 * until no reader flag is set. A CPU does not enter shared mode while a CPU
 * has the spin lock: thus a CPU that wants exclusive mode waits only for the
 * CPUs that are in shared mode at that time.
 *
 * Each side writes its own variable and then reads the variable of the other
 * side, with a full barrier in between: one of the two sees the other.
 */
#define BKL_LINE_SIZE	64	/* the size of a cache line */

static struct bkl_reader {
	volatile int r_active;		/* the CPU holds the lock in shared mode */
	int r_shared;			/* the same, for the CPU itself */
	char r_pad[BKL_LINE_SIZE - 2 * sizeof(int)];
} bkl_readers[CONFIG_MAX_CPUS] __aligned(BKL_LINE_SIZE);

void bkl_lock(void)
{
	unsigned cpu;

	spinlock_lock(&big_kernel_lock);
	for (cpu = 0; cpu < ncpus; cpu++)
		while (bkl_readers[cpu].r_active)
			arch_pause();
	bkl_holder = cpuid + 1;
}

/* Take the big kernel lock in shared mode. */
void bkl_lock_shared(void)
{
	struct bkl_reader *r = &bkl_readers[cpuid];

	for (;;) {
		/* The exchange is a full barrier. */
		(void) __sync_lock_test_and_set(&r->r_active, TRUE);
		if (big_kernel_lock.val == 0) {
			r->r_shared = TRUE;
			return;
		}
		__sync_lock_release(&r->r_active);
		while (big_kernel_lock.val != 0)
			arch_pause();
	}
}

/* Release the big kernel lock in shared mode. */
void bkl_unlock_shared(void)
{
	struct bkl_reader *r = &bkl_readers[cpuid];

	r->r_shared = FALSE;
	__sync_lock_release(&r->r_active);
	send_pending_ipis();
}

/* Tell if this CPU holds the big kernel lock in shared mode. */
int bkl_is_shared(void)
{
	return bkl_readers[cpuid].r_shared;
}

/*
 * Change from shared mode to exclusive mode. The caller has changed no state
 * that the shared mode does not allow: another CPU can take the lock in
 * exclusive mode between the two modes. Then do the requests of other CPUs
 * to this CPU, as context_stop() does after it takes the lock.
 */
void bkl_upgrade(void)
{
	bkl_unlock_shared();
	BKL_LOCK();
	smp_sched_handler();
}

/* Tell if another CPU waits for this CPU to do a request (smp_schedule_sync()). */
int smp_sched_pending(void)
{
	return sched_ipi_data[cpuid].flags != 0;
}

/*
 * Release the big kernel lock. Some boot paths release the lock when no CPU
 * holds it. But a CPU must not release the lock that another CPU holds: then
 * two CPUs run in the kernel at the same time.
 */
void bkl_unlock(void)
{
	unsigned holder = bkl_holder;

	if (holder != 0 && holder != cpuid + 1)
		panic("CPU %d releases the big kernel lock of CPU %d",
			cpuid, holder - 1);
	bkl_holder = 0;
	spinlock_unlock(&big_kernel_lock);
	send_pending_ipis();
}

void wait_for_APs_to_finish_booting(struct proc *pt)
{
	unsigned n = 0;
	int i;

	/* check how many cpus are actually alive */
	for (i = 0 ; i < ncpus ; i++) {
		if (cpu_test_flag(i, CPU_IS_READY))
			n++;
	}
	if (n != ncpus)
		printf("WARNING only %d out of %d cpus booted\n", n, ncpus);

	/* we must let the other CPUs to run in kernel mode first */
	ap_page_table = pt;
	barrier();
	BKL_UNLOCK();
	while (ap_cpus_booted != (n - 1))
		arch_pause();
	/* now we have to take the lock again as we continue execution */
	BKL_LOCK();
}

/*
 * An AP calls this function before it touches its local APIC. The kernel
 * reaches the local APICs through the address in lapic_addr. When the BSP
 * enables paging, this address changes to an address that only the page
 * tables of VM map. Thus the AP waits until the BSP has enabled paging, and
 * then loads the page table that this function returns.
 */
struct proc *ap_wait_for_paging(void)
{
	while (ap_page_table == NULL)
		arch_pause();
	return ap_page_table;
}

void ap_boot_finished(unsigned cpu)
{
	ap_cpus_booted++;
}

void smp_ipi_halt_handler(void)
{
	ipi_ack();
	stop_local_timer();
	arch_smp_halt_cpu();
}

/*
 * Tell 'cpu' to look at its run queue. The IPI goes when this CPU releases
 * the big kernel lock: the target CPU must take the lock anyway, and the
 * send can be slow (a VM exit in a virtual machine). Thus this CPU does not
 * hold the lock while it sends.
 */
void smp_schedule(unsigned cpu)
{
	KTR(KTRC_IPI, KTR_EV_IPI_SEND, cpu, 0, 0, 0);
	get_cpulocal_var(ipi_pending) |= 1U << cpu;
}

/*
 * Idle polling. A CPU that has no work polls for config_idle_poll_us
 * microseconds (boot option idle_poll_us) before it halts. A CPU that gives
 * work to a polling CPU changes its state to IDLE_KICK, and does not send an
 * IPI: an IPI costs a VM exit in a virtual machine, and the wake-up of a
 * halted CPU is slow. The polling CPU has its interrupts disabled: an
 * interrupt waits until the end of the poll.
 */
#define IDLE_RUN	0	/* the CPU does not poll */
#define IDLE_POLL	1	/* the CPU polls */
#define IDLE_KICK	2	/* a CPU gave work to the polling CPU */
#define IDLE_HALT	3	/* the poll ended: the CPU needs an IPI */

static struct {
	volatile int	state;
	char		pad[64 - sizeof(int)];
} idle_state[CONFIG_MAX_CPUS] __aligned(64);

/*
 * Poll for work. Return TRUE if a CPU gave work to this CPU, or FALSE if the
 * time ended: then the CPU must halt. The caller does not hold the big
 * kernel lock, and has its interrupts disabled.
 */
int smp_idle_poll(void)
{
	volatile int *st = &idle_state[cpuid].state;
	u64_t start, now, limit;

	limit = ms_2_cpu_time(1) * (unsigned)config_idle_poll_us / 1000;
	if (limit == 0) {
		*st = IDLE_HALT;
		return FALSE;
	}
	*st = IDLE_POLL;
	__sync_synchronize();
	read_tsc_64(&start);
	while (*st == IDLE_POLL) {
		read_tsc_64(&now);
		if (now - start >= limit &&
		    __sync_bool_compare_and_swap(st, IDLE_POLL, IDLE_HALT))
			return FALSE;
		arch_pause();
	}
	*st = IDLE_RUN;
	return TRUE;
}

/* This CPU leaves the idle state (an interrupt woke it). */
void smp_idle_run(void)
{
	idle_state[cpuid].state = IDLE_RUN;
}

static void send_pending_ipis(void)
{
	unsigned pending = get_cpulocal_var(ipi_pending);
	unsigned cpu;

	get_cpulocal_var(ipi_pending) = 0;
	for (cpu = 0; pending != 0; cpu++, pending >>= 1) {
		if (!(pending & 1))
			continue;
		if (__sync_bool_compare_and_swap(&idle_state[cpu].state,
		    IDLE_POLL, IDLE_KICK))
			continue;
		arch_send_smp_schedule_ipi(cpu);
	}
}

/*
 * Wait until a CPU has done the request in its place. This CPU releases the
 * big kernel lock during the wait, and does the requests of other CPUs to it.
 * Thus the state can be different after the wait, and another CPU can have
 * used the place again.
 */
static void sched_ipi_wait(unsigned cpu)
{
	unsigned mycpu = cpuid;

	BKL_UNLOCK();
	while (sched_ipi_data[cpu].flags != 0) {
		if (sched_ipi_data[mycpu].flags) {
			BKL_LOCK();
			smp_sched_handler();
			BKL_UNLOCK();
		}
	}
	BKL_LOCK();
}

/*
 * tell another cpu about a task to do and return only after the cpu acks that
 * the task is finished. Also wait before it finishes task sent by another cpu
 * to the same one.
 */
static void smp_schedule_sync(struct proc * p, unsigned task)
{
	unsigned cpu;
	u64_t start, end;

	assert(p->p_cpu != cpuid);
	/*
	 * Each cpu has a place for one request. If some other cpu made a request
	 * to the same cpu, wait until it is done before proceeding. Several cpus
	 * can wait: only the first one that has the lock again finds the place
	 * free. The process can move to a different cpu during the wait.
	 */
	while (sched_ipi_data[cpu = p->p_cpu].flags != 0)
		sched_ipi_wait(cpu);

	sched_ipi_data[cpu].data = p;
	sched_ipi_data[cpu].flags = task;
	if (cpu == cpuid) {
		/* The process moved to this cpu, which is in the kernel. */
		smp_sched_handler();
		return;
	}
	__insn_barrier();
	KTR(KTRC_IPI, KTR_EV_IPI_SEND, cpu, task, p->p_endpoint, 0);
	read_tsc_64(&start);
	arch_send_smp_schedule_ipi(cpu);

	/* wait until the destination cpu finishes its job */
	sched_ipi_wait(cpu);
	if (ktr_mask & KTRC_IPI) {
		read_tsc_64(&end);
		ktr_log(KTR_EV_IPI_DONE, cpu, (int) (end - start), 0, 0);
	}
}

/*
 * Tell if p can run on its CPU. A process that is not runnable can still be
 * the current process of its CPU: an RTS flag that the kernel sets on one CPU
 * does not interrupt another CPU, which continues to run the process in user
 * mode until its next kernel entry.
 */
static int proc_may_run(struct proc * p)
{
	return proc_is_runnable(p) || get_cpu_var(p->p_cpu, proc_ptr) == p;
}

void smp_schedule_stop_proc(struct proc * p)
{
	if (proc_may_run(p))
		smp_schedule_sync(p, SCHED_IPI_STOP_PROC);
	else
		RTS_SET(p, RTS_PROC_STOP);
	assert(RTS_ISSET(p, RTS_PROC_STOP));
}

/*
 * Make the CPU of p leave p, after the caller made p not runnable. On return,
 * p does not run and its CPU does not use its context.
 */
void smp_schedule_leave(struct proc * p)
{
	assert(!proc_is_runnable(p));
	if (p->p_cpu != cpuid && get_cpu_var(p->p_cpu, proc_ptr) == p)
		smp_schedule_sync(p, SCHED_IPI_LEAVE);
}

void smp_schedule_vminhibit(struct proc * p)
{
	if (proc_may_run(p))
		smp_schedule_sync(p, SCHED_IPI_VM_INHIBIT);
	else
		RTS_SET(p, RTS_VMINHIBIT);
	assert(RTS_ISSET(p, RTS_VMINHIBIT));
}

/*
 * Stop p, and make its CPU leave p and save the FPU state of p: then the
 * kernel can move p to a different CPU or use its FPU state. The flag is
 * RTS_CPU_STOP, not RTS_PROC_STOP: PM stops and starts processes with
 * RTS_PROC_STOP (SYS_RUNCTL), and smp_schedule_sync() releases the big
 * kernel lock while it waits, thus PM can start p in that time. Stops can
 * overlap for the same reason: a second CPU can stop p while the first one
 * waits. Each stop has a smp_schedule_cpu_go(), and the last one starts p.
 */
void smp_schedule_cpu_stop(struct proc * p)
{
	if (p->p_cpu_stops++ == 0)
		RTS_SET(p, RTS_CPU_STOP);
	if (p->p_cpu != cpuid)
		smp_schedule_sync(p, SCHED_IPI_SAVE_CTX);
	assert(RTS_ISSET(p, RTS_CPU_STOP));
}

/*
 * Tell if the CPU of p uses the context of p: p is its current process, or
 * its FPU has a state of p that is not in memory.
 */
int smp_cpu_has_context(struct proc * p)
{
	return get_cpu_var(p->p_cpu, proc_ptr) == p ||
	    (get_cpu_var(p->p_cpu, fpu_owner) == p &&
	    !get_cpu_var(p->p_cpu, fpu_saved));
}

void smp_schedule_cpu_go(struct proc * p)
{
	assert(p->p_cpu_stops > 0);
	if (--p->p_cpu_stops == 0)
		RTS_UNSET(p, RTS_CPU_STOP);
}


void smp_sched_handler(void)
{
	unsigned flgs;
	unsigned cpu = cpuid;

	flgs = sched_ipi_data[cpu].flags;

	if (flgs) {
		struct proc * p;
		p = sched_ipi_data[cpu].data;
		KTR(KTRC_IPI, KTR_EV_IPI_TASK, flgs, p->p_endpoint, 0, 0);

		if (flgs & SCHED_IPI_STOP_PROC) {
			RTS_SET(p, RTS_PROC_STOP);
		}
		if (flgs & SCHED_IPI_SAVE_CTX) {
			/* all context has been saved already, FPU remains */
			if (proc_used_fpu(p) &&
					get_cpulocal_var(fpu_owner) == p) {
				disable_fpu_exception();
				save_local_fpu(p, FALSE /*retain*/);
				/* we're preparing to migrate somewhere else */
				release_fpu(p);
			}
		}
		if (flgs & SCHED_IPI_VM_INHIBIT) {
			RTS_SET(p, RTS_VMINHIBIT);
		}
	}

	__insn_barrier();
	sched_ipi_data[cpu].flags = 0;
}

/*
 * This function gets always called only after smp_sched_handler() has been
 * already called. It acknowledges the IPI and preempts the current process
 * when a process with a higher priority is ready.
 */
void smp_ipi_sched_handler(void)
{
	struct proc * curr;
	struct proc ** rdy_head;
	int q;

	/* The interrupt entry sends the EOI after this handler. */
	KTR(KTRC_IPI, KTR_EV_IPI_RECV, get_cpulocal_var(proc_ptr)->p_endpoint, 0,
		0, 0);

	/*
	 * Preempt the current process if a process with a higher priority is
	 * ready on this CPU. If the current process cannot run, for example
	 * because smp_sched_handler() stopped it, switch_to_user() picks
	 * another process.
	 */
	curr = get_cpulocal_var(proc_ptr);
	if (curr->p_endpoint == IDLE || !proc_is_runnable(curr) ||
			!(priv(curr)->s_flags & PREEMPTIBLE))
		return;
	rdy_head = get_cpulocal_var(run_q_head);
	for (q = 0; q < curr->p_priority; q++) {
		if (rdy_head[q] != NULL) {
			RTS_SET(curr, RTS_PREEMPTED);
			return;
		}
	}
}

