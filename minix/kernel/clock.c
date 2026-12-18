/* This file contains the architecture-independent clock functionality, which
 * handles time related functions.  Important events that are handled here
 * include setting and monitoring alarm timers and deciding when to
 * (re)schedule processes.  System services can access its services through
 * system calls, such as sys_setalarm().
 *
 * Changes:
 *   Aug 18, 2006   removed direct hardware access etc, MinixPPC (Ingmar Alting)
 *   Oct 08, 2005   reordering and comment editing (A. S. Woodhull)
 *   Mar 18, 2004   clock interface moved to SYSTEM task (Jorrit N. Herder)
 *   Sep 30, 2004   source code documentation updated  (Jorrit N. Herder)
 *   Sep 24, 2004   redesigned alarm timers  (Jorrit N. Herder)
 */

#include <minix/endpoint.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "clock.h"

#include "dtrace.h"

#ifdef USE_WATCHDOG
#include "watchdog.h"
#endif

/* Function prototype for PRIVATE functions.
 */
static void load_update(void);
static void clock_advance(unsigned ticks);
static void set_realtime_ticks(uint64_t ticks);
static void set_monotonic_ticks(uint64_t ticks);

/* The CLOCK's timers queue. The functions in <minix/timers.h> operate on this.
 * Each system process possesses a single synchronous alarm timer. If other
 * kernel parts want to use additional timers, they must declare their own
 * persistent (static) timer structure, which can be passed to the clock
 * via (re)set_kernel_timer().
 * When a timer expires its watchdog function is run by the CLOCK task.
 */
static minix_timer_t *clock_timers;	/* queue of CLOCK timers */

/* Number of ticks to adjust realtime by. A negative value implies slowing
 * down realtime, a positive value implies speeding it up.
 */
static int32_t adjtime_delta = 0;

/* Set while the boot CPU is idle with the timer set for more than a tick. */
static int idle_tickless;

/* The longest time that the boot CPU is idle with no interrupt. */
#define IDLE_MAX_TICKS	system_hz

/*
 * Initialize the clock variables.
 */
void
init_clock(void)
{
	char *value;

	/* Initialize clock information structure. */
	memset(&kclockinfo, 0, sizeof(kclockinfo));

	/* Get clock tick frequency. */
	value = env_get("hz");
	if (value != NULL)
		kclockinfo.hz = atoi(value);
	if (value == NULL || kclockinfo.hz < 2 || kclockinfo.hz > 50000)
		kclockinfo.hz = DEFAULT_HZ;

	/*
	 * The boot option tickbase=N starts the tick counters at N, as
	 * INITIAL_JIFFIES of Linux. With a value shortly before 2^32, the
	 * 32-bit counters wrap soon after the boot, and a test can check the
	 * code that uses them.
	 */
	value = env_get("tickbase");
	if (value != NULL)
		kclockinfo.uptime = kclockinfo.realtime =
		    (clock_t) strtoul(value, NULL, 0);

	/* Load average data initialization. */
	memset(&kloadinfo, 0, sizeof(kloadinfo));
}

/*
 * Advance the time of the system by 'ticks' ticks. The boot CPU counts the
 * ticks with the TSC: thus the time stays correct when a timer interrupt
 * comes late, and when the CPU skips ticks while it is idle.
 */
static void clock_advance(unsigned ticks)
{
	int adjusting = (adjtime_delta != 0);

	while (ticks-- > 0) {
		if (kclockinfo.uptime == UINT32_MAX)
			set_monotonic_ticks(get_monotonic64() + 1);
		else
			kclockinfo.uptime++;

		/* if adjtime_delta has ticks remaining, apply one to realtime.
		 * limit changes to every other tick.
		 */
		if (adjtime_delta != 0 && kclockinfo.uptime & 0x1) {
			/* go forward or stay behind */
			if (adjtime_delta > 0)
				set_realtime_ticks(get_realtime64() + 2);
			adjtime_delta += (adjtime_delta > 0) ? -1 : +1;
		} else if (kclockinfo.realtime == UINT32_MAX) {
			set_realtime_ticks(get_realtime64() + 1);
		} else {
			kclockinfo.realtime++;
		}
	}

	/* An adjustment changes the real time against the monotonic time. */
	if (adjusting)
		clock_timepage_update();
}

/*
 * Give the time page the monotonic time and the real time of the system, as
 * offsets from the time since the boot. The time since the boot follows the
 * TSC, as the uptime of the boot CPU does (see arch_timepage_init()). While adjtime(2)
 * changes the speed of the real time, the page does not give the real time:
 * the offset changes by a tick at each step, and a process could see the
 * real time go back.
 */
void clock_timepage_update(void)
{
	int64_t ticks;

	if (!(ktimepage.tp_flags & MINIX_TP_MONOTONIC))
		return;

	ticks = (int64_t) (get_realtime64() - get_monotonic64());
	ktimepage.tp_seq++;
	__insn_barrier();
	ktimepage.tp_mono_base = (int64_t) kclockinfo.boottime * 1000000000LL;
	ktimepage.tp_real_base = ktimepage.tp_mono_base +
	    (int64_t) ticks * 1000000000LL / system_hz;
	ktimepage.tp_flags = MINIX_TP_MONOTONIC |
	    (adjtime_delta == 0 ? MINIX_TP_REALTIME : 0);
	__insn_barrier();
	ktimepage.tp_seq++;
}

#ifdef CONFIG_SMP
/* Return 1 if all the CPUs other than this CPU are idle. */
static int others_idle(void)
{
	unsigned cpu;

	for (cpu = 0; cpu < ncpus; cpu++)
		if (cpu != cpuid && !get_cpu_var(cpu, cpu_is_idle))
			return 0;
	return 1;
}
#endif

/*
 * The boot CPU keeps the time of the system. When it is idle and no other
 * CPU runs a process, it need not take an interrupt at each tick: it sets
 * its timer to the expiry of the first kernel timer, at most IDLE_MAX_TICKS
 * ahead, and clock_idle_end() counts the ticks that it skipped. This is
 * the idle of FreeBSD with one-shot event timers (kern_clocksource.c). An
 * other CPU that stops to be idle wakes the boot CPU (see
 * context_stop_idle()), so that the time advances while a process runs.
 * Return the ticks for arch_idle_timer_set(), or 0: then the caller must
 * start the timer for the next tick. The caller sets the timer after it
 * releases the big kernel lock: the timer is a register of this CPU, and
 * the access can be slow (a VM exit in a virtual machine).
 */
unsigned clock_idle_start(void)
{
	int ticks = IDLE_MAX_TICKS;

	assert(cpu_is_bsp(cpuid));
	if (config_no_tickless)
		return 0;
#ifdef USE_WATCHDOG
	if (watchdog_enabled)
		return 0;	/* the watchdog counts the timer interrupts */
#endif
#ifdef CONFIG_SMP
	if (!others_idle())
		return 0;
#endif
	if (clock_timers != NULL) {
		int left = (int) (tmr_exp_time(clock_timers) -
		    kclockinfo.uptime);
		if (left < ticks)
			ticks = left;
	}
	if (ticks <= 1 || !arch_idle_timer_ok())
		return 0;
	idle_tickless = 1;
	return ticks;
}

/*
 * The boot CPU stops to be idle. If it skipped ticks, count them and run the
 * kernel timers that expired. The kernel calls this before it handles the
 * interrupt that woke the CPU, after it started the timer for the next tick
 * (see context_stop_idle()).
 */
void clock_idle_end(void)
{
	if (!idle_tickless)
		return;
	idle_tickless = 0;
	clock_advance(arch_ticks_elapsed());
	if (clock_timers != NULL &&
	    tmr_has_expired(clock_timers, kclockinfo.uptime))
		tmrs_exptimers(&clock_timers, kclockinfo.uptime, NULL);
}

/* Return 1 if the boot CPU is idle with no timer interrupt at each tick. */
int clock_tickless(void)
{
	return idle_tickless;
}

/*
 * The boot processor's timer interrupt handler. In addition to non-boot cpus
 * it keeps real time and notifies the clock task if need be.
 */
int timer_int_handler(void)
{
	/* Update user and system accounting times. Charge the current process
	 * for user time. If the current process is not billable, that is, if a
	 * non-user process is running, charge the billable process for system
	 * time as well.  Thus the unbillable process' user time is the billable
	 * user's system time.
	 */

	struct proc * p, * billp;

	/* FIXME watchdog for slave cpus! */
#ifdef USE_WATCHDOG
	/*
	 * we need to know whether local timer ticks are happening or whether
	 * the kernel is locked up. We don't care about overflows as we only
	 * need to know that it's still ticking or not
	 */
	watchdog_local_timer_ticks++;
#endif

	if (cpu_is_bsp(cpuid))
		clock_advance(arch_ticks_elapsed());

	/* Update user and system accounting times. Charge the current process
	 * for user time. If the current process is not billable, that is, if a
	 * non-user process is running, charge the billable process for system
	 * time as well.  Thus the unbillable process' user time is the billable
	 * user's system time.
	 */

	p = get_cpulocal_var(proc_ptr);
	billp = get_cpulocal_var(bill_ptr);

	/* DTrace profile probe: the process and its program counter. */
	DTK_PROBE(DTK_PROFILE_TICK, p, p->p_reg.pc, 0, 0, 0, 0);

	p->p_user_time++;

	if (! (priv(p)->s_flags & BILLABLE)) {
		billp->p_sys_time++;
	}

	/* Decrement virtual timers, if applicable. We decrement both the
	 * virtual and the profile timer of the current process, and if the
	 * current process is not billable, the timer of the billed process as
	 * well.  If any of the timers expire, do_clocktick() will send out
	 * signals.
	 */
	if ((p->p_misc_flags & MF_VIRT_TIMER) && (p->p_virt_left > 0)) {
		p->p_virt_left--;
	}
	if ((p->p_misc_flags & MF_PROF_TIMER) && (p->p_prof_left > 0)) {
		p->p_prof_left--;
	}
	if (! (priv(p)->s_flags & BILLABLE) &&
			(billp->p_misc_flags & MF_PROF_TIMER) &&
			(billp->p_prof_left > 0)) {
		billp->p_prof_left--;
	}

	/*
	 * Check if a process-virtual timer expired. Check current process, but
	 * also bill_ptr - one process's user time is another's system time, and
	 * the profile timer decreases for both!
	 */
	vtimer_check(p);

	if (p != billp)
		vtimer_check(billp);

	/* Update load average. */
	load_update();

	if (cpu_is_bsp(cpuid)) {
		/*
		 * If a timer expired, notify the clock task.  Keep in mind
		 * that clock tick values may overflow, so we must only look at
		 * relative differences, and only if there are timers at all.
		 */
		if (clock_timers != NULL &&
		    tmr_has_expired(clock_timers, kclockinfo.uptime))
			tmrs_exptimers(&clock_timers, kclockinfo.uptime, NULL);

#ifdef DEBUG_SERIAL
		if (kinfo.do_serial_debug)
			do_ser_debug();
#endif

	}

	arch_timer_int_handler();

	return(1);					/* reenable interrupts */
}

/*===========================================================================*
 *				get_realtime				     *
 *===========================================================================*/
clock_t get_realtime(void)
{
  /* Get and return the current wall time in ticks since boot. */
  return(kclockinfo.realtime);
}

/*
 * Give the real time in ticks since the boot, in 64 bits.
 */
uint64_t get_realtime64(void)
{
  return ((uint64_t) kclockinfo.realtime_hi << 32) | kclockinfo.realtime;
}

/*
 * Give the number of ticks since the boot, in 64 bits.
 */
uint64_t get_monotonic64(void)
{
  return ((uint64_t) kclockinfo.uptime_hi << 32) | kclockinfo.uptime;
}

/*
 * Set a 64-bit tick counter under the sequence number: see struct kclockinfo.
 */
static void set_ticks(volatile clock_t *lo, volatile uint32_t *hi,
	uint64_t ticks)
{
  kclockinfo.seq++;
  __insn_barrier();
  *lo = (clock_t) ticks;
  *hi = (uint32_t) (ticks >> 32);
  __insn_barrier();
  kclockinfo.seq++;
}

static void set_realtime_ticks(uint64_t ticks)
{
  set_ticks(&kclockinfo.realtime, &kclockinfo.realtime_hi, ticks);
}

static void set_monotonic_ticks(uint64_t ticks)
{
  set_ticks(&kclockinfo.uptime, &kclockinfo.uptime_hi, ticks);
}

/*===========================================================================*
 *				set_realtime				     *
 *===========================================================================*/
void set_realtime(uint64_t newrealtime)
{
  set_realtime_ticks(newrealtime);
  clock_timepage_update();
}

/*===========================================================================*
 *				set_adjtime_delta			     *
 *===========================================================================*/
void set_adjtime_delta(int32_t ticks)
{
  adjtime_delta = ticks;
  clock_timepage_update();
}

/*===========================================================================*
 *				get_monotonic				     *
 *===========================================================================*/
clock_t get_monotonic(void)
{
  /* Get and return the number of ticks since boot. */
  return(kclockinfo.uptime);
}

/*
 * Give the current tick: the tick that getticks(3) gives from the time page.
 * The boot CPU counts kclockinfo.uptime some time after the TSC passes a
 * tick, and later when it is idle: then the uptime is behind. A process that
 * compares a tick from getticks(3) with the time stamp of a notification
 * must not see a time stamp before its tick. Without a valid time page, give
 * the uptime.
 */
clock_t get_current_ticks(void)
{
#if defined(__i386__) || defined(__x86_64__)
  u64_t tsc, delta, ns, ticks;

  if (ktimepage.tp_flags & MINIX_TP_MONOTONIC) {
	read_tsc_64(&tsc);
	delta = tsc - ktimepage.tp_tsc_base;
	if ((i64_t) delta < 0)
		delta = 0;
	ns = (delta >> 32) * ktimepage.tp_mult +
	    (((delta & 0xffffffffULL) * ktimepage.tp_mult) >> 32);
	ticks = ns / 1000 * system_hz / 1000000;
	if ((clock_t) ticks - kclockinfo.uptime < (clock_t) INT32_MAX)
		return (clock_t) ticks;
  }
#endif
  return(kclockinfo.uptime);
}

/*===========================================================================*
 *				set_boottime				     *
 *===========================================================================*/
void set_boottime(time_t newboottime)
{
  kclockinfo.boottime = newboottime;
  clock_timepage_update();
}

/*===========================================================================*
 *				get_boottime				     *
 *===========================================================================*/
time_t get_boottime(void)
{
  /* Get and return the number of seconds since the UNIX epoch. */
  return(kclockinfo.boottime);
}

/*===========================================================================*
 *				set_kernel_timer			     *
 *===========================================================================*/
void set_kernel_timer(
  minix_timer_t *tp,			/* pointer to timer structure */
  clock_t exp_time,			/* expiration monotonic time */
  tmr_func_t watchdog,			/* watchdog to be called */
  int arg				/* argument for watchdog function */
)
{
/* Insert the new timer in the active timers list. Always update the
 * next timeout time by setting it to the front of the active list.
 */
  (void)tmrs_settimer(&clock_timers, tp, exp_time, watchdog, arg, NULL, NULL);
}

/*===========================================================================*
 *				reset_kernel_timer			     *
 *===========================================================================*/
void reset_kernel_timer(
  minix_timer_t *tp			/* pointer to timer structure */
)
{
/* The timer pointed to by 'tp' is no longer needed. Remove it from both the
 * active and expired lists. Always update the next timeout time by setting
 * it to the front of the active list.
 */
  if (tmr_is_set(tp))
	(void)tmrs_clrtimer(&clock_timers, tp, NULL, NULL);
}

/*===========================================================================*
 *				load_update				     *
 *===========================================================================*/
static void load_update(void)
{
	u16_t slot;
	int enqueued = 0, q;
	struct proc *p;
	struct proc **rdy_head;

	/* Load average data is stored as a list of numbers in a circular
	 * buffer. Each slot accumulates _LOAD_UNIT_SECS of samples of
	 * the number of runnable processes. Computations can then
	 * be made of the load average over variable periods, in the
	 * user library (see getloadavg(3)).
	 */
	slot = (kclockinfo.uptime / system_hz / _LOAD_UNIT_SECS) %
	    _LOAD_HISTORY;
	/* Clear each slot from the last slot to this slot: the boot CPU can
	 * skip ticks while it is idle (see clock_idle_start()).
	 */
	while (slot != kloadinfo.proc_last_slot) {
		kloadinfo.proc_last_slot =
		    (kloadinfo.proc_last_slot + 1) % _LOAD_HISTORY;
		kloadinfo.proc_load_history[kloadinfo.proc_last_slot] = 0;
	}

	rdy_head = get_cpulocal_var(run_q_head);
	/* Cumulation. How many processes are ready now? */
	for(q = 0; q < NR_SCHED_QUEUES; q++) {
		for(p = rdy_head[q]; p != NULL; p = p->p_nextready) {
			enqueued++;
		}
	}

	kloadinfo.proc_load_history[slot] += enqueued;

	/* Up-to-dateness. */
	kloadinfo.last_clock = kclockinfo.uptime;
}

int boot_cpu_init_timer(unsigned freq)
{
	if (init_local_timer(freq))
		return -1;

	if (register_local_timer_handler(
				(irq_handler_t) timer_int_handler))
		return -1;

	return 0;
}

int app_cpu_init_timer(unsigned freq)
{
	if (init_local_timer(freq))
		return -1;

	return 0;
}
