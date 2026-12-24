/* This file takes care of those system calls that deal with time.
 *
 * The entry points into this file are
 *   do_getres:		perform the CLOCK_GETRES system call
 *   do_gettime:	perform the CLOCK_GETTIME system call
 *   do_settime:	perform the CLOCK_SETTIME system call
 *   do_time:		perform the GETTIMEOFDAY system call
 *   do_stime:		perform the STIME system call
 */

#include "pm.h"
#include <minix/callnr.h>
#include <minix/com.h>
#include <signal.h>
#include <sys/time.h>
#include "mproc.h"

/*===========================================================================*
 *				slot_cputime				     *
 *===========================================================================*/
static int
slot_cputime(struct mproc *rmp, uint64_t *ticks)
{
/* Add the CPU time (user and system) of one slot to 'ticks'. */
  clock_t user_time, sys_time;
  int r;

  if ((r = sys_times(rmp->mp_endpoint, &user_time, &sys_time, NULL,
      NULL)) != OK)
	return r;
  *ticks += (uint64_t) user_time + (uint64_t) sys_time;
  return OK;
}

/*===========================================================================*
 *				cputime					     *
 *===========================================================================*/
static int
cputime(clockid_t clk, uint64_t *ticks)
{
/* Give the CPU time of the clock 'clk' (CLOCK_THREAD_CPUTIME_ID or
 * CLOCK_PROCESS_CPUTIME_ID with the selector in the low bits), in ticks.
 * A thread clock selects a thread of the process of the caller. A process
 * clock gives the time of all threads of the process.
 */
  struct mproc *rmp, *leader;
  int id, slot, r;

  id = clk & __CLOCK_CPUTIME_MASK;
  *ticks = 0;
  switch (clk & ~__CLOCK_CPUTIME_MASK) {
  case CLOCK_THREAD_CPUTIME_ID:
	if (id == 0)
		return slot_cputime(mp, ticks);
	/* The low bits of an endpoint give its slot. */
	slot = _ENDPOINT_P(id);
	if (slot < 0 || slot >= NR_PROCS)
		return EINVAL;
	rmp = &mproc[slot];
	if ((rmp->mp_flags & (IN_USE | EXITING)) != IN_USE ||
	    (rmp->mp_endpoint & __CLOCK_CPUTIME_MASK) != id ||
	    group_leader(rmp) != group_leader(mp))
		return EINVAL;
	return slot_cputime(rmp, ticks);
  case CLOCK_PROCESS_CPUTIME_ID:
	if (id == 0)
		leader = group_leader(mp);
	else if ((leader = find_proc(id)) == NULL)
		return EINVAL;
	/* A process that exited has no clock, also while PM still has its
	 * slot.
	 */
	if ((leader->mp_flags & (IN_USE | EXITING)) != IN_USE)
		return EINVAL;
	for (rmp = &mproc[0]; rmp < &mproc[NR_PROCS]; rmp++) {
		if ((rmp->mp_flags & (IN_USE | EXITING)) != IN_USE ||
		    group_leader(rmp) != leader)
			continue;
		if ((r = slot_cputime(rmp, ticks)) != OK)
			return r;
	}
	return OK;
  default:
	return EINVAL;
  }
}

/*===========================================================================*
 *				do_gettime				     *
 *===========================================================================*/
int
do_gettime(void)
{
  uint64_t ticks, realtime, clock;
  time_t boottime;
  int s;

  if (m_in.m_lc_pm_time.clk_id & (CLOCK_THREAD_CPUTIME_ID |
      CLOCK_PROCESS_CPUTIME_ID)) {
	if ((s = cputime(m_in.m_lc_pm_time.clk_id, &clock)) != OK)
		return s;
	mp->mp_reply.m_pm_lc_time.sec = clock / system_hz;
	mp->mp_reply.m_pm_lc_time.nsec =
	    (uint32_t) ((clock % system_hz) * 1000000000ULL / system_hz);
	return OK;
  }

  if ( (s=getuptime64(&ticks, &realtime, &boottime)) != OK)
  	panic("do_time couldn't get uptime: %d", s);

  switch (m_in.m_lc_pm_time.clk_id) {
	case CLOCK_REALTIME:
		clock = realtime;
		break;
	case CLOCK_MONOTONIC:
		clock = ticks;
		break;
	default:
		return EINVAL; /* invalid/unsupported clock_id */
  }

  mp->mp_reply.m_pm_lc_time.sec = boottime + (clock / system_hz);
  mp->mp_reply.m_pm_lc_time.nsec =
	(uint32_t) ((clock % system_hz) * 1000000000ULL / system_hz);

  return(OK);
}

/*===========================================================================*
 *				do_getres				     *
 *===========================================================================*/
int
do_getres(void)
{
  uint64_t ticks;

  /* The CPU time clocks count clock ticks. */
  if ((m_in.m_lc_pm_time.clk_id & (CLOCK_THREAD_CPUTIME_ID |
      CLOCK_PROCESS_CPUTIME_ID)) &&
      cputime(m_in.m_lc_pm_time.clk_id, &ticks) != OK)
	return EINVAL;

  switch (m_in.m_lc_pm_time.clk_id & ~__CLOCK_CPUTIME_MASK) {
	case CLOCK_THREAD_CPUTIME_ID:
	case CLOCK_PROCESS_CPUTIME_ID:
		mp->mp_reply.m_pm_lc_time.sec = 0;
		mp->mp_reply.m_pm_lc_time.nsec = 1000000000 / system_hz;
		return(OK);
  }
  switch (m_in.m_lc_pm_time.clk_id) {
	case CLOCK_REALTIME:
	case CLOCK_MONOTONIC:
		/* tv_sec is always 0 since system_hz is an int */
		mp->mp_reply.m_pm_lc_time.sec = 0;
		mp->mp_reply.m_pm_lc_time.nsec = 1000000000 / system_hz;
		return(OK);
	default:
		return EINVAL; /* invalid/unsupported clock_id */
  }
}

/*===========================================================================*
 *				do_settime				     *
 *===========================================================================*/
int
do_settime(void)
{
  int s;

  if (mp->mp_effuid != SUPER_USER) {
      return(EPERM);
  }

  switch (m_in.m_lc_pm_time.clk_id) {
	case CLOCK_REALTIME:
		s = sys_settime(m_in.m_lc_pm_time.now, m_in.m_lc_pm_time.clk_id,
			m_in.m_lc_pm_time.sec, m_in.m_lc_pm_time.nsec);
		return(s);
	case CLOCK_MONOTONIC: /* monotonic cannot be changed */
	default:
		return EINVAL; /* invalid/unsupported clock_id */
  }
}

/*===========================================================================*
 *				do_time					     *
 *===========================================================================*/
int
do_time(void)
{
/* Perform the time(tp) system call. */
  struct timespec tv;

  (void)clock_time(&tv);

  mp->mp_reply.m_pm_lc_time.sec = tv.tv_sec;
  mp->mp_reply.m_pm_lc_time.nsec = tv.tv_nsec;
  return(OK);
}

/*===========================================================================*
 *				do_stime				     *
 *===========================================================================*/
int
do_stime(void)
{
/* Perform the stime(tp) system call. Retrieve the system's uptime (ticks
 * since boot) and pass the new time in seconds at system boot to the kernel.
 */
  uint64_t uptime, realtime;
  time_t boottime;
  int s;

  if (mp->mp_effuid != SUPER_USER) {
      return(EPERM);
  }
  if ( (s=getuptime64(&uptime, &realtime, &boottime)) != OK)
      panic("do_stime couldn't get uptime: %d", s);
  boottime = m_in.m_lc_pm_time.sec - (realtime/system_hz);

  s= sys_stime(boottime);		/* Tell kernel about boottime */
  if (s != OK)
	panic("pm: sys_stime failed: %d", s);

  return(OK);
}
