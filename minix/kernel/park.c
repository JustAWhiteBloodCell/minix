/*
 * The PARK and UNPARK calls: the park and the unpark of the threads of a
 * process, for the mutexes and condition variables of libpthread. The
 * kernel does them, so that a wait and a wake-up do not need a call to PM.
 * See "Park in the kernel" in docs/kernel-threads.md.
 *
 * A thread that parks gets the run flag RTS_PARKED. An unpark of a thread
 * that does not park sets PARK_UNPARKED: the next park of that thread
 * returns EALREADY at once. A stop of a parked thread ends the park with
 * EINTR, so that PM can deliver a signal and do _lwp_wakeup(2).
 *
 * An unpark also ends the wait of a thread of a service in POOLRECV, with
 * EINTR (pool_unpark()): a service such as VFS can wake a thread that waits
 * for requests. An unpark before the POOLRECV makes it return EINTR at once
 * (park_take_unpark()).
 */

#include "kernel/kernel.h"
#include "kernel/proc.h"
#include "kernel/proto.h"

#include <minix/endpoint.h>
#include <sys/time.h>
#include <assert.h>

/* Bits of p_park_flags. */
#define PARK_UNPARKED	0x1	/* the next park returns EALREADY */

static void park_timeout(int proc_nr);

/*
 * Return TRUE if 'rp' is a thread of the process of 'caller': the two slots
 * use the same page table.
 */
static int same_process(const struct proc *caller, const struct proc *rp)
{
  return caller->p_seg.p_cr3 != 0 &&
	rp->p_seg.p_cr3 == caller->p_seg.p_cr3;
}

/*
 * End the park of 'rp' with 'result' as the result of the call.
 */
static void park_end(struct proc *rp, int result)
{
  assert(RTS_ISSET(rp, RTS_PARKED));

  if (tmr_is_set(&rp->p_park_timer))
	reset_kernel_timer(&rp->p_park_timer);
  rp->p_reg.retreg = result;
  RTS_UNSET(rp, RTS_PARKED);
}

/*
 * Find thread 'e' of the process of 'caller'. Return NULL if 'e' is not a
 * thread of that process.
 */
static struct proc *find_thread(struct proc *caller, endpoint_t e)
{
  struct proc *rp;
  int n;

  if (!isokendpt(e, &n) || iskerneln(n))
	return NULL;
  rp = proc_addr(n);
  if (isemptyp(rp) || !same_process(caller, rp))
	return NULL;
  return rp;
}

/*
 * Unpark thread 'rp'. If it does not park, its next park returns at once.
 * With 'follow', the caller parks in the same call: the thread can take the
 * CPU of the caller.
 */
static void unpark_proc(struct proc *rp, int follow)
{
  if (RTS_ISSET(rp, RTS_PARKED)) {
#ifdef CONFIG_SMP
	if (follow)
		park_follow(rp);
#endif
	park_end(rp, OK);
  } else if (!pool_unpark(rp))
	rp->p_park_flags |= PARK_UNPARKED;
}

/*
 * Return TRUE if an unpark of 'rp' came while it did not park, and clear
 * it. POOLRECV then returns EINTR at once.
 */
int park_take_unpark(struct proc *rp)
{
  if (!(rp->p_park_flags & PARK_UNPARKED))
	return FALSE;
  rp->p_park_flags &= ~PARK_UNPARKED;
  return TRUE;
}

static int unpark_one(struct proc *caller, endpoint_t e)
{
  struct proc *rp;

  if ((rp = find_thread(caller, e)) == NULL)
	return ESRCH;
  unpark_proc(rp, FALSE /*follow*/);
  return OK;
}

/*
 * Change the time-out 'mp' to the clock tick at which the park ends. Return
 * ETIMEDOUT if the time-out has already come. The current tick comes from
 * the TSC, as the tick of clock_gettime(2): kclockinfo.uptime can be behind
 * while the boot CPU is idle.
 */
static int park_ticks(const struct minix_park *mp, clock_t *expp)
{
  int64_t ticks, now;
  clock_t cur;
  uint32_t ns_per_tick;

  if (mp->mp_sec < 0 || mp->mp_nsec < 0 || mp->mp_nsec >= 1000000000)
	return EINVAL;

  /* Round up: the thread must not continue before the time-out. */
  ns_per_tick = 1000000000U / system_hz;
  ticks = mp->mp_sec * system_hz +
	((uint32_t) mp->mp_nsec + ns_per_tick - 1) / ns_per_tick;

  cur = get_current_ticks();
  if (mp->mp_flags & TIMER_ABSTIME) {
	switch (mp->mp_clock) {
	case CLOCK_MONOTONIC:
		now = (int64_t) (get_monotonic64() +
		    (clock_t) (cur - get_monotonic()));
		break;
	case CLOCK_REALTIME:
		now = (int64_t) (get_realtime64() +
		    (clock_t) (cur - get_monotonic()));
		break;
	default:
		return EINVAL;
	}
	ticks -= (int64_t) get_boottime() * system_hz + now;
  } else {
	/* The call came at some time in the current tick: one more tick
	 * makes sure that the time-out does not end early.
	 */
	ticks++;
  }

  if (ticks <= 0)
	return ETIMEDOUT;
  if (ticks > INT32_MAX)
	ticks = INT32_MAX;

  *expp = cur + (clock_t) ticks;
  return OK;
}

/*
 * The PARK call. First unpark thread 'unpark' if it is not NONE. Then wait
 * until an unpark, a stop of the caller, or the time-out at 'mp_addr' (if
 * it is not 0).
 */
int do_park(struct proc *caller, endpoint_t unpark, vir_bytes mp_addr)
{
  struct minix_park mp;
  struct proc *rp = NULL;
  clock_t exp_time;
  int r = OK;

  if (iskernelp(caller))
	return EPERM;

  if (unpark != NONE && (rp = find_thread(caller, unpark)) == NULL)
	return ESRCH;

  if (caller->p_park_flags & PARK_UNPARKED) {
	caller->p_park_flags &= ~PARK_UNPARKED;
	r = EALREADY;
  } else if (mp_addr != 0) {
	if (data_copy(caller->p_endpoint, mp_addr, KERNEL, (vir_bytes) &mp,
	    sizeof(mp)) != OK)
		r = EFAULT;
	else
		r = park_ticks(&mp, &exp_time);
  }

  /* The caller does not park: it continues, and so does the thread that it
   * unparks.
   */
  if (r != OK) {
	if (rp != NULL)
		unpark_proc(rp, FALSE /*follow*/);
	return r;
  }

  if (mp_addr != 0)
	set_kernel_timer(&caller->p_park_timer, exp_time, park_timeout,
	    proc_nr(caller));

  /* The return value of the call goes in the registers of the caller now;
   * park_end() changes it when the park ends.
   */
  RTS_SET(caller, RTS_PARKED);
  if (rp != NULL)
	unpark_proc(rp, TRUE /*follow*/);
  return OK;
}

/*
 * The UNPARK call. With 'lwps_addr' 0, unpark thread 'lwp_or_count'. Else
 * unpark the 'lwp_or_count' threads in the array at 'lwps_addr'; ignore the
 * IDs that are not threads of the process.
 */
int do_unpark(struct proc *caller, endpoint_t lwp_or_count,
	vir_bytes lwps_addr)
{
  endpoint_t lwps[UNPARK_MAX];
  int i, count;

  if (iskernelp(caller))
	return EPERM;

  if (lwps_addr == 0)
	return unpark_one(caller, lwp_or_count);

  count = (int) lwp_or_count;
  if (count < 0 || count > UNPARK_MAX)
	return EINVAL;
  if (data_copy(caller->p_endpoint, lwps_addr, KERNEL, (vir_bytes) lwps,
      count * sizeof(lwps[0])) != OK)
	return EFAULT;

  for (i = 0; i < count; i++)
	(void) unpark_one(caller, lwps[i]);
  return OK;
}

/*
 * The time-out of the park of the process in slot 'proc_nr' came.
 */
static void park_timeout(int proc_nr)
{
  struct proc *rp = proc_addr(proc_nr);

  if (RTS_ISSET(rp, RTS_PARKED))
	park_end(rp, ETIMEDOUT);
}

/*
 * The process 'rp' is stopped. If it parks, end the park with EINTR: PM stops
 * a thread before it delivers a signal and for _lwp_wakeup(2).
 */
void park_stop(struct proc *rp)
{
  if (RTS_ISSET(rp, RTS_PARKED))
	park_end(rp, EINTR);
}

/*
 * The slot 'rp' ends: stop its time-out and clear its park state.
 */
void park_clear(struct proc *rp)
{
  if (tmr_is_set(&rp->p_park_timer))
	reset_kernel_timer(&rp->p_park_timer);
  rp->p_park_flags = 0;
}

/*
 * The slot 'rp' is a new copy of another slot (fork): it has no park state.
 */
void park_init(struct proc *rp)
{
  tmr_inittimer(&rp->p_park_timer);
  rp->p_park_flags = 0;
}
