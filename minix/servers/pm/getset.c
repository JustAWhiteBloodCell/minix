/* This file handles the 6 system calls that get and set uids and gids.
 * It also handles getpid(), setsid(), getsid(), setpgid(), getpgid() and
 * getpgrp().  The code for each one is so tiny that it hardly seemed
 * worthwhile to make each a separate function.
 */

#include "pm.h"
#include <minix/callnr.h>
#include <minix/endpoint.h>
#include <assert.h>
#include <limits.h>
#include <minix/com.h>
#include <signal.h>
#include "mproc.h"

static void share_ids(struct mproc *rmp);

/*===========================================================================*
 *				do_get					     *
 *===========================================================================*/
int
do_get(void)
{
/* Handle PM_GETUID, PM_GETGID, PM_GETGROUPS, PM_GETPID, PM_GETPGRP, PM_GETSID,
 * PM_GETPGID, PM_ISSETUGID.
 */
  register struct mproc *rmp = mp;
  int r;
  int ngroups;

  switch(call_nr) {
	case PM_GETGROUPS:
		ngroups = m_in.m_lc_pm_groups.num;
		if (ngroups > NGROUPS_MAX || ngroups < 0)
			return(EINVAL);

		if (ngroups == 0) {
			r = MP_NGROUPS(rmp);
			break;
		}

		if (ngroups < MP_NGROUPS(rmp))
			/* Asking for less groups than available */
			return(EINVAL);

		r = sys_datacopy(SELF, (vir_bytes) MP_GROUPS(rmp), who_e,
			m_in.m_lc_pm_groups.ptr,
			MP_NGROUPS(rmp) * sizeof(gid_t));

		if (r != OK)
			return(r);

		r = MP_NGROUPS(rmp);
		break;
	case PM_GETUID:
		r = rmp->mp_realuid;
		rmp->mp_reply.m_pm_lc_getuid.euid = rmp->mp_effuid;
		break;

	case PM_GETGID:
		r = rmp->mp_realgid;
		rmp->mp_reply.m_pm_lc_getgid.egid = rmp->mp_effgid;
		break;

	case PM_GETPID:
		r = mproc[who_p].mp_pid;
		rmp->mp_reply.m_pm_lc_getpid.parent_pid =
		    mproc[group_leader(rmp)->mp_parent].mp_pid;
		break;

	case PM_GETPGRP:
		r = rmp->mp_procgrp;
		break;

	case PM_GETSID:
	case PM_GETPGID:
	{
		struct mproc *target;
		pid_t p = m_in.m_lc_pm_getsid.pid;
		target = p ? find_proc(p) : &mproc[who_p];
		r = ESRCH;
		if (target)
			r = (call_nr == PM_GETSID) ? target->mp_session :
			    target->mp_procgrp;
		break;
	}
	case PM_ISSETUGID:
		r = !!(rmp->mp_flags & TAINTED);
		break;

	default:
		r = EINVAL;
		break;
  }
  return(r);
}

/*===========================================================================*
 *				get_ids					     *
 *===========================================================================*/
static void
get_ids(const struct mproc *rmp, uid_t ids[6])
{
/* The user and group IDs of slot 'rmp'. A gid_t is a uid_t. */
  ids[0] = rmp->mp_realuid;
  ids[1] = rmp->mp_effuid;
  ids[2] = rmp->mp_svuid;
  ids[3] = rmp->mp_realgid;
  ids[4] = rmp->mp_effgid;
  ids[5] = rmp->mp_svgid;
}

/*===========================================================================*
 *				do_set					     *
 *===========================================================================*/
int
do_set(void)
{
/* Handle PM_SETUID, PM_SETEUID, PM_SETGID, PM_SETGROUPS, PM_SETEGID, and
 * SETSID. These calls have in common that, if successful, they will be
 * forwarded to VFS as well.
 */
  register struct mproc *rmp = mp;
  message m;
  int r, i;
  int ngroups;
  uid_t uid;
  gid_t gid;
  gid_t groups[NGROUPS_MAX];
  uid_t ids[6];
  int groups_changed = FALSE, set;

  memset(&m, 0, sizeof(m));
  get_ids(rmp, ids);

  switch(call_nr) {
	case PM_SETUID:
		uid = m_in.m_lc_pm_setuid.uid;
		/* NetBSD specific semantics: setuid(geteuid()) may fail. */
		if (rmp->mp_realuid != uid && rmp->mp_effuid != SUPER_USER)
			return(EPERM);
		/* BSD semantics: always update all three fields. */
		rmp->mp_realuid = uid;
		rmp->mp_effuid = uid;
		rmp->mp_svuid = uid;

		m.m_type = VFS_PM_SETUID;
		m.VFS_PM_ENDPT = rmp->mp_endpoint;
		m.VFS_PM_EID = rmp->mp_effuid;
		m.VFS_PM_RID = rmp->mp_realuid;

		break;

	case PM_SETEUID:
		uid = m_in.m_lc_pm_setuid.uid;
		/* BSD semantics: seteuid(geteuid()) may fail. */
		if (rmp->mp_realuid != uid && rmp->mp_svuid != uid &&
		    rmp->mp_effuid != SUPER_USER)
			return(EPERM);
		rmp->mp_effuid = uid;

		m.m_type = VFS_PM_SETUID;
		m.VFS_PM_ENDPT = rmp->mp_endpoint;
		m.VFS_PM_EID = rmp->mp_effuid;
		m.VFS_PM_RID = rmp->mp_realuid;

		break;

	case PM_SETGID:
		gid = m_in.m_lc_pm_setgid.gid;
		if (rmp->mp_realgid != gid && rmp->mp_effuid != SUPER_USER)
			return(EPERM);
		rmp->mp_realgid = gid;
		rmp->mp_effgid = gid;
		rmp->mp_svgid = gid;

		m.m_type = VFS_PM_SETGID;
		m.VFS_PM_ENDPT = rmp->mp_endpoint;
		m.VFS_PM_EID = rmp->mp_effgid;
		m.VFS_PM_RID = rmp->mp_realgid;

		break;

	case PM_SETEGID:
		gid = m_in.m_lc_pm_setgid.gid;
		if (rmp->mp_realgid != gid && rmp->mp_svgid != gid &&
		    rmp->mp_effuid != SUPER_USER)
			return(EPERM);
		rmp->mp_effgid = gid;

		m.m_type = VFS_PM_SETGID;
		m.VFS_PM_ENDPT = rmp->mp_endpoint;
		m.VFS_PM_EID = rmp->mp_effgid;
		m.VFS_PM_RID = rmp->mp_realgid;

		break;

	case PM_SETGROUPS:
		if (rmp->mp_effuid != SUPER_USER)
			return(EPERM);

		ngroups = m_in.m_lc_pm_groups.num;

		if (ngroups > NGROUPS_MAX || ngroups < 0)
			return(EINVAL);

		if (ngroups > 0 && m_in.m_lc_pm_groups.ptr == 0)
			return(EFAULT);

		/* Check the groups before the change: an error leaves the
		 * groups of the process as they are.
		 */
		r = sys_datacopy(who_e, m_in.m_lc_pm_groups.ptr, SELF,
			     (vir_bytes) groups, ngroups * sizeof(gid_t));
		if (r != OK)
			return(r);

		for (i = 0; i < ngroups; i++) {
			if (groups[i] > GID_MAX)
				return(EINVAL);
		}
		if ((set = groupset_get(ngroups, groups)) < 0)
			return(ENOMEM);
		/* The same list of groups gives the same set. */
		groups_changed = (set != rmp->mp_groupset);
		groupset_unref(rmp->mp_groupset);
		rmp->mp_groupset = set;

		m.m_type = VFS_PM_SETGROUPS;
		m.VFS_PM_ENDPT = rmp->mp_endpoint;
		m.VFS_PM_GROUP_NO = MP_NGROUPS(rmp);
		m.VFS_PM_GROUP_ADDR = (char *) MP_GROUPS(rmp);

		break;
	case PM_SETSID:
		/* A process group leader cannot make a new session: the
		 * other processes of its group would stay in the old one.
		 */
		if (rmp->mp_procgrp == rmp->mp_pid) return(EPERM);
		set_procgrp(group_leader(rmp), rmp->mp_pid, rmp->mp_pid);
		group_leader(rmp)->mp_tpgid = 0;	/* no terminal yet */

		m.m_type = VFS_PM_SETSID;
		m.VFS_PM_ENDPT = rmp->mp_endpoint;

		break;

	default:
		return(EINVAL);
  }

  /* As on NetBSD, a change of a user or group ID marks the process for
   * issetugid(2) until its next exec.
   */
  {
	uid_t now[6];

	get_ids(rmp, now);
	if (memcmp(ids, now, sizeof(ids)) != 0 || groups_changed)
		rmp->mp_flags |= TAINTED;
  }

  share_ids(rmp);

  /* Send the request to VFS. VFS applies the change to all slots of the
   * process.
   */
  tell_vfs(rmp, &m);

  /* Do not reply until VFS has processed the request */
  return(SUSPEND);
}

/*===========================================================================*
 *				set_procgrp				     *
 *===========================================================================*/
void
set_procgrp(struct mproc *leader, pid_t session, pid_t procgrp)
{
/* Put the process of the leader slot 'leader', with all its threads, in a
 * session and a process group.
 */
  struct mproc *rmp;

  FOR_EACH_PROC(rmp) {
	if (!(rmp->mp_flags & IN_USE))
		continue;
	if (rmp == leader || ((rmp->mp_flags & THREAD) &&
	    &mproc[rmp->mp_leader] == leader)) {
		rmp->mp_session = session;
		rmp->mp_procgrp = procgrp;
	}
  }
}

/*===========================================================================*
 *				share_ids				     *
 *===========================================================================*/
static void
share_ids(struct mproc *rmp)
{
/* Slot 'rmp' changed the user and group IDs. The IDs and the TAINTED flag
 * belong to the process: copy them to all slots of the process.
 */
  struct mproc *leader, *tmp;

  leader = group_leader(rmp);
  FOR_EACH_PROC(tmp) {
	if (tmp == rmp || !(tmp->mp_flags & IN_USE))
		continue;
	if (tmp != leader && !((tmp->mp_flags & THREAD) &&
	    &mproc[tmp->mp_leader] == leader))
		continue;
	tmp->mp_realuid = rmp->mp_realuid;
	tmp->mp_effuid = rmp->mp_effuid;
	tmp->mp_svuid = rmp->mp_svuid;
	tmp->mp_realgid = rmp->mp_realgid;
	tmp->mp_effgid = rmp->mp_effgid;
	tmp->mp_svgid = rmp->mp_svgid;
	if (tmp->mp_groupset != rmp->mp_groupset) {
		groupset_ref(rmp->mp_groupset);
		groupset_unref(tmp->mp_groupset);
		tmp->mp_groupset = rmp->mp_groupset;
	}
	tmp->mp_flags |= rmp->mp_flags & TAINTED;
  }
}

/*===========================================================================*
 *				do_setpgid				     *
 *===========================================================================*/
int
do_setpgid(void)
{
/* Perform the setpgid(pid, pgid) system call. A process can put itself or
 * one of its children in a process group of its session.
 */
  struct mproc *caller, *target, *rmp;
  pid_t pid, pgid;

  caller = group_leader(mp);
  pid = m_in.m_lc_pm_setpgid.pid;
  pgid = m_in.m_lc_pm_setpgid.pgid;

  if (pid < 0 || pgid < 0)
	return(EINVAL);
  if (pid == 0)
	pid = caller->mp_pid;
  if (pgid == 0)
	pgid = pid;

  if ((target = find_proc(pid)) == NULL)
	return(ESRCH);
  target = group_leader(target);
  if (target != caller && &mproc[target->mp_parent] != caller)
	return(ESRCH);
  /* A parent can move a child only before the child does exec. */
  if (target != caller && target->mp_execed)
	return(EACCES);

  /* The process must stay in its session, and a session leader cannot
   * leave its process group.
   */
  if (target->mp_session != caller->mp_session)
	return(EPERM);
  if (target->mp_pid == target->mp_session)
	return(EPERM);

  /* A group other than the new group of the process itself must have a
   * process in the session.
   */
  if (pgid != target->mp_pid) {
	FOR_EACH_PROC(rmp)
		if ((rmp->mp_flags & IN_USE) && rmp->mp_procgrp == pgid &&
		    rmp->mp_session == caller->mp_session)
			break;
	if (rmp == NULL)
		return(EPERM);
  }

  set_procgrp(target, target->mp_session, pgid);
  return(OK);
}

/*===========================================================================*
 *			groupset_get, groupset_ref, groupset_unref	     *
 *===========================================================================*/
int
groupset_get(int ngroups, const gid_t *groups)
{
/* Find the set with the list 'groups' of 'ngroups' groups, or make one, and
 * give the caller a reference to it. Return the set, or -1 if all sets are in
 * use.
 */
  struct groupset *gs;
  int set, free_set = -1;

  if (ngroups == 0)
	return 0;

  for (set = 1; set < NR_GROUPSETS; set++) {
	gs = &groupsets[set];
	if (gs->gs_refs == 0) {
		if (free_set < 0)
			free_set = set;
		continue;
	}
	if (gs->gs_ngroups == ngroups &&
	    memcmp(gs->gs_groups, groups, ngroups * sizeof(gid_t)) == 0) {
		gs->gs_refs++;
		return set;
	}
  }

  if (free_set < 0)
	return -1;

  gs = &groupsets[free_set];
  gs->gs_refs = 1;
  gs->gs_ngroups = ngroups;
  memcpy(gs->gs_groups, groups, ngroups * sizeof(gid_t));
  return free_set;
}

void
groupset_ref(int set)
{
/* A new slot has set 'set'. */
  if (set != 0)
	groupsets[set].gs_refs++;
}

void
groupset_unref(int set)
{
/* A slot does not have set 'set' any more. */
  if (set != 0) {
	assert(groupsets[set].gs_refs > 0);
	groupsets[set].gs_refs--;
  }
}
