/* This file contains some utility routines for PM.
 *
 * The entry points are:
 *   get_free_pid:	get a free process or group id
 *   find_param:	look up a boot monitor parameter
 *   find_proc:		return process pointer from pid number
 *   nice_to_priority	convert nice level to priority queue
 *   pm_isokendpt:	check the validity of an endpoint
 *   tell_vfs:		send a request to VFS on behalf of a process
 *   set_rusage_times:	store user and system times in rusage structure
 */

#include "pm.h"
#include <sys/resource.h>
#include <sys/stat.h>
#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/endpoint.h>
#include <assert.h>
#include <fcntl.h>
#include <signal.h>		/* needed only because mproc.h needs it */
#include "mproc.h"

#include <minix/config.h>
#include <minix/timers.h>
#include <machine/archtypes.h>
#include "kernel/const.h"
#include "kernel/config.h"
#include "kernel/type.h"
#include "kernel/proc.h"

/* A bit for each slot in use: finds these slots without a read of 'mproc'. */
static bitchunk_t slots_used[BITMAP_CHUNKS(NR_PROCS)];

/* The slots that a fork has chosen and does not use yet. */
static bitchunk_t slots_reserved[BITMAP_CHUNKS(NR_PROCS)];

/*===========================================================================*
 *				slot_use, slot_free			     *
 *===========================================================================*/
void slot_use(int slot)
{
/* Slot 'slot' of 'mproc' gets a process or a thread. */
  assert(!GET_BIT(slots_used, slot));
  SET_BIT(slots_used, slot);
  procs_in_use++;
}

void slot_free(int slot)
{
/* The process or the thread of slot 'slot' is gone. */
  assert(GET_BIT(slots_used, slot));
  UNSET_BIT(slots_used, slot);
  procs_in_use--;
  groupset_unref(mproc[slot].mp_groupset);
  mproc[slot].mp_groupset = 0;
}

/*===========================================================================*
 *			slot_reserve, slot_unreserve, slot_is_free	     *
 *===========================================================================*/
void slot_reserve(int slot)
{
/* Keep free slot 'slot' for a fork while PM does not have its lock. A reserved
 * slot is not in use: FOR_EACH_PROC() does not find it.
 */
  assert(slot_is_free(slot));
  SET_BIT(slots_reserved, slot);
  procs_in_use++;
}

void slot_unreserve(int slot)
{
  assert(GET_BIT(slots_reserved, slot));
  UNSET_BIT(slots_reserved, slot);
  procs_in_use--;
}

int slot_is_free(int slot)
{
  return !GET_BIT(slots_used, slot) && !GET_BIT(slots_reserved, slot);
}

/*===========================================================================*
 *				vm_call_begin, vm_call_end		     *
 *===========================================================================*/
void vm_call_begin(struct mproc *rmp)
{
/* Release the PM lock for a call to VM that can take a long time. As long as
 * 'mp_busy' is set, the other threads of PM do not end slot 'rmp' and do not
 * deliver its signals: VM must not get VM_WILLEXIT for a process that it copies.
 */
  assert(!call_pending(rmp));
  rmp->mp_busy = TRUE;
  srv_unlock(&pm_lock);
}

void vm_call_end(struct mproc *rmp)
{
/* Take the lock again. All state of PM can be different now, but 'rmp' is still
 * the same process. The caller clears 'mp_busy' at the end of the work.
 */
  srv_lock_exclusive(&pm_lock);
  assert(rmp->mp_busy);
}

/*===========================================================================*
 *				proc_next, proc_prev			     *
 *===========================================================================*/
struct mproc *proc_next(const struct mproc *rmp)
{
/* Return the slot in use after 'rmp', or the first one if 'rmp' is NULL. Return
 * NULL if there is none.
 */
  int slot = (rmp == NULL) ? 0 : (int) (rmp - mproc) + 1;
  bitchunk_t bits;

  while (slot < NR_PROCS) {
	bits = MAP_CHUNK(slots_used, slot) >> CHUNK_OFFSET(slot);
	if (bits != 0)
		return &mproc[slot + __builtin_ctz(bits)];
	slot += BITCHUNK_BITS - CHUNK_OFFSET(slot);
  }
  return NULL;
}

struct mproc *proc_prev(const struct mproc *rmp)
{
/* Return the slot in use before 'rmp', or the last one if 'rmp' is NULL. Return
 * NULL if there is none.
 */
  int slot = (rmp == NULL) ? NR_PROCS : (int) (rmp - mproc);

  while (--slot >= 0)
	if (GET_BIT(slots_used, slot))
		return &mproc[slot];
  return NULL;
}

/*===========================================================================*
 *				get_free_pid				     *
 *===========================================================================*/
pid_t get_free_pid()
{
  static pid_t next_pid = INIT_PID + 1;		/* next pid to be assigned */
  register struct mproc *rmp;			/* check process table */
  int t;					/* zero if pid still free */

  /* Find a free pid for the child and put it in the table. */
  do {
	t = 0;
	next_pid = (next_pid < NR_PIDS ? next_pid + 1 : INIT_PID + 1);
	FOR_EACH_PROC(rmp)
		if (rmp->mp_pid == next_pid || rmp->mp_procgrp == next_pid ||
		    rmp->mp_session == next_pid) {
			t = 1;
			break;
		}
  } while (t);					/* 't' = 0 means pid free */
  return(next_pid);
}

/*===========================================================================*
 *				find_param				     *
 *===========================================================================*/
char *
find_param(const char *name)
{
  register const char *namep;
  register char *envp;

  for (envp = (char *) monitor_params; *envp != 0;) {
	for (namep = name; *namep != 0 && *namep == *envp; namep++, envp++)
		;
	if (*namep == '\0' && *envp == '=')
		return(envp + 1);
	while (*envp++ != 0)
		;
  }
  return(NULL);
}

/*===========================================================================*
 *				find_proc  				     *
 *===========================================================================*/
struct mproc *find_proc(lpid)
pid_t lpid;
{
  register struct mproc *rmp;

  FOR_EACH_PROC(rmp)
	if ((rmp->mp_flags & IN_USE) && rmp->mp_pid == lpid)
		return(rmp);

  return(NULL);
}

/*===========================================================================*
 *				nice_to_priority			     *
 *===========================================================================*/
int nice_to_priority(int nice, unsigned* new_q)
{
	if (nice < PRIO_MIN || nice > PRIO_MAX) return(EINVAL);

	*new_q = MAX_USER_Q + (nice-PRIO_MIN) * (MIN_USER_Q-MAX_USER_Q+1) /
	    (PRIO_MAX-PRIO_MIN+1);

	/* Neither of these should ever happen. */
	if ((signed) *new_q < MAX_USER_Q) *new_q = MAX_USER_Q;
	if (*new_q > MIN_USER_Q) *new_q = MIN_USER_Q;

	return (OK);
}

/*===========================================================================*
 *				pm_isokendpt			 	     *
 *===========================================================================*/
int pm_isokendpt(int endpoint, int *proc)
{
	*proc = _ENDPOINT_P(endpoint);
	if (*proc < 0 || *proc >= NR_PROCS)
		return EINVAL;
	if (endpoint != mproc[*proc].mp_endpoint)
		return EDEADEPT;
	if (!(mproc[*proc].mp_flags & IN_USE))
		return EDEADEPT;
	return OK;
}

/*===========================================================================*
 *				tell_vfs			 	     *
 *===========================================================================*/
void tell_vfs(rmp, m_ptr)
struct mproc *rmp;
message *m_ptr;
{
/* Send a request to VFS, without blocking.
 */
  int r;

  if (call_pending(rmp))
	panic("tell_vfs: not idle: %d", m_ptr->m_type);

  r = asynsend3(VFS_PROC_NR, m_ptr, AMF_NOREPLY);
  if (r != OK)
  	panic("unable to send to VFS: %d", r);

  rmp->mp_flags |= VFS_CALL;
}

/*===========================================================================*
 *				set_rusage_times		 	     *
 *===========================================================================*/
void
set_rusage_times(struct rusage * r_usage, clock_t user_time, clock_t sys_time)
{
	u64_t usec;

	usec = (u64_t) user_time * 1000000 / sys_hz();
	r_usage->ru_utime.tv_sec = usec / 1000000;
	r_usage->ru_utime.tv_usec = usec % 1000000;

	usec = (u64_t) sys_time * 1000000 / sys_hz();
	r_usage->ru_stime.tv_sec = usec / 1000000;
	r_usage->ru_stime.tv_usec = usec % 1000000;
}
