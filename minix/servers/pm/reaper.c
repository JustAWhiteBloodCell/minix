/* This file deals with reapers. A reaper is a process that becomes the parent
 * of the orphans below it instead of INIT: when a process exits, its children
 * go to its reaper. The FreeBSD shim gives procctl(2) with PROC_REAP_* with
 * this call: for example, pkg(8) collects the processes of package scripts.
 *
 * The entry points into this file are:
 *   do_reaper:		perform the REAPER system call
 *   reaper_of:		find the reaper of a process
 */

#include "pm.h"
#include <signal.h>
#include "mproc.h"

/*===========================================================================*
 *				reaper_of				     *
 *===========================================================================*/
int
reaper_of(int slot)
{
/* Return the slot of the reaper of process 'slot': the nearest ancestor that
 * is a reaper and does not exit, or INIT.
 */
	int p, n;

	p = mproc[slot].mp_parent;
	for (n = 0; n < NR_PROCS && p != INIT_PROC_NR; n++) {
		if (mproc[p].mp_reaper &&
		    (mproc[p].mp_flags & (IN_USE | EXITING)) == IN_USE)
			return p;
		if (mproc[p].mp_parent == p)
			break;
		p = mproc[p].mp_parent;
	}
	return INIT_PROC_NR;
}

/*===========================================================================*
 *				is_process				     *
 *===========================================================================*/
static int
is_process(struct mproc *rmp)
{
/* Return TRUE if 'rmp' is the leader slot of a user process. A process
 * that its parent waited for is not one: its slot stays in use until VFS
 * ends the process, but wait(2) already returned it.
 */

	return (rmp->mp_flags & (IN_USE | THREAD | PRIV_PROC | TOLD_PARENT)) ==
	    IN_USE;
}

/*===========================================================================*
 *				reaper_status				     *
 *===========================================================================*/
static void
reaper_status(int reaper, struct pm_reaper_info *ri)
{
/* Fill in the state of the processes of 'reaper'. */
	struct mproc *rmp;
	int slot;

	ri->ri_reaper = mproc[reaper].mp_pid;
	ri->ri_pid = -1;
	FOR_EACH_PROC(rmp) {
		if (!is_process(rmp))
			continue;
		slot = (int) (rmp - mproc);
		if (slot == reaper)
			continue;
		if (rmp->mp_parent == reaper) {
			ri->ri_children++;
			if (ri->ri_pid == -1)
				ri->ri_pid = rmp->mp_pid;
		}
		if (reaper_of(slot) == reaper)
			ri->ri_descendants++;
	}
}

/*===========================================================================*
 *				reaper_kill				     *
 *===========================================================================*/
static void
reaper_kill(int reaper, int sig, int children, struct pm_reaper_info *ri)
{
/* Send signal 'sig' from the caller to the descendants of 'reaper', or to
 * its children only. The caller is not one of them. A signal can end a process and change the parents of
 * other processes: thus collect the pids first.
 */
	static pid_t pids[NR_PROCS];
	struct mproc *rmp;
	int i, n, slot;

	n = 0;
	FOR_EACH_PROC(rmp) {
		if (!is_process(rmp) || (rmp->mp_flags & EXITING))
			continue;
		slot = (int) (rmp - mproc);
		if (slot == reaper)
			continue;
		if (children ? rmp->mp_parent == reaper :
		    reaper_of(slot) == reaper)
			pids[n++] = rmp->mp_pid;
	}

	ri->ri_fpid = -1;
	for (i = 0; i < n; i++) {
		if (check_sig_user(pids[i], sig) == OK)
			ri->ri_killed++;
		else if (ri->ri_fpid == -1)
			ri->ri_fpid = pids[i];
	}
}

/*===========================================================================*
 *				do_reaper				     *
 *===========================================================================*/
int
do_reaper(void)
{
/* Perform the REAPER system call for the process of the caller. */
	struct pm_reaper_info ri;
	struct mproc *leader;
	int slot, sig;

	leader = group_leader(mp);
	slot = (int) (leader - mproc);
	memset(&ri, 0, sizeof(ri));

	switch (m_in.m_lc_pm_reaper.op) {
	case PM_REAPER_ACQUIRE:
		if (leader->mp_reaper)
			return EBUSY;
		leader->mp_reaper = TRUE;
		return OK;

	case PM_REAPER_RELEASE:
		if (!leader->mp_reaper)
			return EINVAL;
		leader->mp_reaper = FALSE;
		return OK;

	case PM_REAPER_STATUS:
		ri.ri_owned = leader->mp_reaper;
		if (!ri.ri_owned)
			slot = reaper_of(slot);
		ri.ri_init = (slot == INIT_PROC_NR);
		reaper_status(slot, &ri);
		break;

	case PM_REAPER_KILL:
		sig = m_in.m_lc_pm_reaper.sig;
		if (!leader->mp_reaper || sig <= 0 || sig >= _NSIG)
			return EINVAL;
		reaper_kill(slot, sig,
		    (m_in.m_lc_pm_reaper.flags & PM_REAPER_CHILDREN) != 0, &ri);
		break;

	default:
		return EINVAL;
	}

	return sys_datacopy(SELF, (vir_bytes) &ri, who_e,
	    m_in.m_lc_pm_reaper.addr, sizeof(ri));
}
