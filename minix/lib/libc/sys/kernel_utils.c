/*
 * This file contains the main routine for retrieval of the kernel information
 * page, as well as abstraction routines for retrieval of specific values from
 * this kernel-mapped user information structure.  These routines may be used
 * from both userland and system services, and their accesses are considered to
 * establish part of the userland ABI.  Do not add routines here that are not
 * for retrieval of userland ABI fields (e.g., clock information)!  Also, since
 * these functions are MINIX3 specific, their names should contain - preferably
 * be prefixed with - "minix_".
 */

#define _MINIX_SYSTEM

#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>
#include <minix/param.h>
#include <assert.h>
#include <stdint.h>
#include <time.h>
#if defined(__i386__)
#include <minix/cpufeature.h>
#endif

extern struct minix_kerninfo *_minix_kerninfo;
void __minix_init(void);

/*
 * Get a pointer to the kernel information page. A constructor of libc gets
 * the page at start-up. A constructor that runs before it, for example the
 * one of libpthread in a static program, makes libc get the page here.
 */
struct minix_kerninfo *
get_minix_kerninfo(void)
{

	if (_minix_kerninfo == NULL)
		__minix_init();
	assert(_minix_kerninfo != NULL);

	return _minix_kerninfo;
}

/*
 * Obtain the initial stack pointer for a new userland process.  This value
 * is used by routines that set up the stack when executing a new program.
 * It is used for userland exec(2) and in various system services.
 */
vir_bytes
minix_get_user_sp(void)
{
	struct minix_kerninfo *ki;

	/* All information is obtained from the kernel information page. */
	ki = get_minix_kerninfo();

	/*
	 * Check whether we can retrieve the user stack pointer value from the
	 * kuserinfo structure.  In general, this test is the correct one to
	 * see whether the kuserinfo structure has a certain field.
	 */
	if ((ki->ki_flags & MINIX_KIF_USERINFO) &&
	    KUSERINFO_HAS_FIELD(ki->kuserinfo, kui_user_sp)) {
		return ki->kuserinfo->kui_user_sp;
	}

	/*
	 * Otherwise, fall back to legacy support: retrieve the value from the
	 * kinfo structure.  This field will eventually be removed.
	 */
	return ki->kinfo->user_sp;
}

/*
 * Read the time page of the kernel. Give the nanoseconds since the boot, the
 * monotonic and the real time at the boot, and the flags of the page. Return
 * 0 on success, or -1 if there is no valid page.
 */
static int
timepage_read(uint64_t *up, int64_t *mono, int64_t *real, uint32_t *flags)
{
#if defined(__i386__) || defined(__x86_64__)
	struct minix_kerninfo *ki;
	volatile struct minix_timepage *tp;
	uint32_t seq, mult, lo, hi;
	uint64_t base, delta;
#if defined(__i386__)
	static int has_lfence = -1;
#endif

	ki = get_minix_kerninfo();
	if (!(ki->ki_flags & MINIX_KIF_TIMEPAGE))
		return -1;
	tp = ki->timepage;

	for (;;) {
		seq = tp->tp_seq;
		__insn_barrier();
		if (tp->tp_version != MINIX_TIMEPAGE_VERSION)
			return -1;
		*flags = tp->tp_flags;
		mult = tp->tp_mult;
		base = tp->tp_tsc_base;
		*mono = tp->tp_mono_base;
		*real = tp->tp_real_base;
		/*
		 * The TSC read must not come before the earlier loads of the
		 * process: else the process can see a time that is older than
		 * a time that it read from memory before, for example from
		 * another process. lfence orders them; it needs SSE2.
		 */
#if defined(__x86_64__)
		__asm __volatile("lfence; rdtsc" : "=a" (lo), "=d" (hi));
#else
		if (has_lfence < 0)
			has_lfence = (_cpufeature(_CPUF_I386_SSE2) != 0);
		if (has_lfence)
			__asm __volatile("lfence; rdtsc" : "=a" (lo), "=d" (hi));
		else
			__asm __volatile("rdtsc" : "=a" (lo), "=d" (hi));
#endif
		__insn_barrier();
		if (!(seq & 1) && tp->tp_seq == seq)
			break;
	}
	if (!(*flags & MINIX_TP_MONOTONIC))
		return -1;

	delta = (((uint64_t) hi << 32) | lo) - base;
	if ((int64_t) delta < 0)
		delta = 0;
	*up = (delta >> 32) * mult + (((delta & 0xffffffffULL) * mult) >> 32);
	return 0;
#else
	return -1;
#endif
}

/*
 * Read the clock 'clock_id' (CLOCK_MONOTONIC or CLOCK_REALTIME) from the time
 * page of the kernel, without a call to PM. Return 0 on success, or -1 if
 * the page does not give this clock: then the caller must ask PM.
 */
int
minix_timepage_gettime(int clock_id, struct timespec *ts)
{
	uint64_t up;
	int64_t mono, real, total;
	uint32_t flags;

	if (clock_id != CLOCK_MONOTONIC && clock_id != CLOCK_REALTIME)
		return -1;
	if (timepage_read(&up, &mono, &real, &flags) != 0)
		return -1;
	if (clock_id == CLOCK_REALTIME && !(flags & MINIX_TP_REALTIME))
		return -1;

	total = (int64_t) up + (clock_id == CLOCK_REALTIME ? real : mono);
	ts->tv_sec = (time_t) (total / 1000000000LL);
	ts->tv_nsec = (long) (total % 1000000000LL);
	return 0;
}

/*
 * Give the nanoseconds since the boot from the time page. The kernel counts
 * its clock ticks from the same TSC value, but some time after the TSC
 * passes them: thus a tick from this time is the current tick. Return 0 on
 * success, or -1 if there is no valid page.
 */
int
minix_timepage_uptime(uint64_t *ns)
{
	int64_t mono, real;
	uint32_t flags;

	return timepage_read(ns, &mono, &real, &flags);
}
