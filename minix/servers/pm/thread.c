/* Kernel threads. A process is a group of slots: the leader and its threads.
 * All slots of a group share the address space (VM), the file descriptors
 * (VFS), the PID and the signal actions. See docs/kernel-threads.md.
 *
 * The entry points into this file are:
 *   do_thread_create:	make a thread in the process of the caller
 *   do_thread_exit:	end the calling thread
 *   thread_call:	tell how to do a PM call from a thread
 *   thread_end:	start to end a thread slot
 *   thread_done:	release a thread slot after its exit
 *   group_exit:	end all threads of a process, then the process
 */

#include "pm.h"
#include <assert.h>
#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/vm.h>
#include <signal.h>
#include "mproc.h"

/*===========================================================================*
 *				group_leader				     *
 *===========================================================================*/
struct mproc *
group_leader(struct mproc *rmp)
{
/* Return the leader of the process of slot 'rmp'. */

	if (rmp->mp_flags & THREAD)
		return &mproc[rmp->mp_leader];
	return rmp;
}

/*===========================================================================*
 *				do_thread_create			     *
 *===========================================================================*/
int
do_thread_create(void)
{
/* Make a thread in the process of the caller. The thread starts at 'entry'
 * with stack pointer 'stack' and TLS base 'tls'. The reply
 * comes when VFS knows the thread; the reply value is the endpoint of the
 * thread.
 */
	struct mproc *leader, *rmc;
	endpoint_t ep;
	message m;
	int slot, r;

	if (mp->mp_flags & PRIV_PROC)
		return EPERM;

	leader = group_leader(mp);
	if (leader->mp_flags & GROUP_EXIT)
		return EAGAIN;

	if ((slot = get_free_slot(mp)) < 0)
		return EAGAIN;

	if ((r = vm_thread(mp->mp_endpoint, slot, &ep)) != OK)
		return r;

	/* PM may not fail after vm_thread(): VM has called sys_fork(). */
	rmc = &mproc[slot];
	procs_in_use++;
	*rmc = *leader;
	rmc->mp_flags = IN_USE | THREAD | (leader->mp_flags & TAINTED);
	rmc->mp_endpoint = ep;
	rmc->mp_leader = (int) (leader - mproc);
	rmc->mp_parent = rmc->mp_leader;
	rmc->mp_creator = who_p;
	rmc->mp_threads = 0;
	rmc->mp_eventsub = NO_EVENTSUB;
	rmc->mp_tracer = NO_TRACER;
	rmc->mp_trace_flags = 0;
	rmc->mp_sigmask = mp->mp_sigmask;
	sigemptyset(&rmc->mp_sigpending);
	sigemptyset(&rmc->mp_ksigpending);
	sigemptyset(&rmc->mp_sigtrace);
	rmc->mp_child_utime = 0;
	rmc->mp_child_stime = 0;
	rmc->mp_exitstatus = 0;
	rmc->mp_sigstatus = 0;
	memset(rmc->mp_interval, 0, sizeof(rmc->mp_interval));
	rmc->mp_started = getticks();
	leader->mp_threads++;

	/* Set the registers and the TLS base of the thread. sys_exec() also
	 * makes the thread runnable when its scheduling starts.
	 */
	if ((r = sys_exec(ep, m_in.m_lc_pm_thread.stack, (vir_bytes) rmc->mp_name,
	    m_in.m_lc_pm_thread.entry, 0 /*ps_str*/)) != OK)
		panic("do_thread_create: sys_exec failed: %d", r);
	if ((r = sys_settls(ep, m_in.m_lc_pm_thread.tls)) != OK)
		panic("do_thread_create: sys_settls failed: %d", r);

	memset(&m, 0, sizeof(m));
	m.m_type = VFS_PM_THREAD;
	m.VFS_PM_ENDPT = ep;
	m.VFS_PM_PENDPT = leader->mp_endpoint;
	m.VFS_PM_CPID = leader->mp_pid;
	m.VFS_PM_REUID = -1;
	m.VFS_PM_REGID = -1;

	tell_vfs(rmc, &m);

	return SUSPEND;
}

/*===========================================================================*
 *				do_thread_exit				     *
 *===========================================================================*/
int
do_thread_exit(void)
{
/* End the calling thread. The leader slot stays until all other threads
 * have ended: then the process exits with status 0.
 */

	if (mp->mp_flags & THREAD) {
		thread_end(mp);
		return SUSPEND;
	}

	if (mp->mp_threads == 0) {
		exit_proc(mp, 0, FALSE /*dump_core*/);
		return SUSPEND;
	}

	mp->mp_flags |= THREAD_WAIT;
	return SUSPEND;
}

/*===========================================================================*
 *				thread_call				     *
 *===========================================================================*/
int
thread_call(int call_nr)
{
/* Tell how PM does call 'call_nr' for a thread: THREAD_CALL_SELF for the
 * thread itself, THREAD_CALL_LEADER for the leader (the call changes state
 * of the process), or THREAD_CALL_NO if threads cannot do the call yet.
 */

	switch (call_nr) {
	case PM_ITIMER:
		return THREAD_CALL_LEADER;
	case PM_WAIT4:
	case PM_EXEC:
	case PM_PTRACE:
	case PM_SETUID:
	case PM_SETEUID:
	case PM_SETGID:
	case PM_SETEGID:
	case PM_SETGROUPS:
	case PM_SETSID:
	case PM_SRV_FORK:
	case PM_SRV_KILL:
	case PM_PROCEVENTMASK:
		return THREAD_CALL_NO;
	default:
		return THREAD_CALL_SELF;
	}
}

/*===========================================================================*
 *				thread_end				     *
 *===========================================================================*/
void
thread_end(struct mproc *rmp)
{
/* Start to end thread slot 'rmp'. VFS replies with VFS_PM_EXIT_REPLY, and
 * then exit_restart() calls thread_done(). If the thread waits for VFS, end
 * it after the reply.
 */
	message m;
	int r;

	assert(rmp->mp_flags & THREAD);

	if (rmp->mp_flags & EXITING)
		return;

	if (!(rmp->mp_flags & PROC_STOPPED)) {
		if ((r = sys_stop(rmp->mp_endpoint)) != OK)
			panic("thread_end: sys_stop failed: %d", r);
		rmp->mp_flags |= PROC_STOPPED;
	}

	if (rmp->mp_flags & (VFS_CALL | EVENT_CALL)) {
		rmp->mp_flags |= THREAD_END;
		return;
	}

	if ((r = vm_willexit(rmp->mp_endpoint)) != OK)
		panic("thread_end: vm_willexit failed: %d", r);

	memset(&m, 0, sizeof(m));
	m.m_type = VFS_PM_EXIT;
	m.VFS_PM_ENDPT = rmp->mp_endpoint;

	tell_vfs(rmp, &m);

	rmp->mp_flags &= (IN_USE | VFS_CALL | THREAD | PROC_STOPPED);
	rmp->mp_flags |= EXITING;
}

/*===========================================================================*
 *				thread_done				     *
 *===========================================================================*/
void
thread_done(struct mproc *rmp)
{
/* The kernel, VM and VFS have released thread slot 'rmp'. Release the PM
 * slot. If it was the last thread, continue the exit of the process.
 */
	struct mproc *leader, *tmp;

	leader = group_leader(rmp);
	assert(leader->mp_threads > 0);
	leader->mp_threads--;

	/* A fork or a thread of this thread that waits for VFS gets no reply:
	 * the slot can be in use by another process when VFS replies.
	 */
	for (tmp = &mproc[0]; tmp < &mproc[NR_PROCS]; tmp++) {
		if ((tmp->mp_flags & (IN_USE | VFS_CALL)) == (IN_USE | VFS_CALL)
		    && tmp->mp_creator == rmp - mproc)
			tmp->mp_flags |= NEW_PARENT;
	}

	rmp->mp_pid = 0;
	rmp->mp_flags = 0;
	procs_in_use--;

	if (leader->mp_threads > 0)
		return;

	if (leader->mp_flags & GROUP_EXIT) {
		/* Exit after a VFS call of the leader: see restart_sigs(). */
		if (!(leader->mp_flags & (VFS_CALL | EVENT_CALL)))
			exit_proc(leader, leader->mp_exitstatus,
			    !!(leader->mp_flags & GROUP_CORE));
	} else if (leader->mp_flags & THREAD_WAIT) {
		exit_proc(leader, 0, FALSE /*dump_core*/);
	}
}

/*===========================================================================*
 *				group_exit				     *
 *===========================================================================*/
void
group_exit(struct mproc *rmp, int exit_status, int dump_core)
{
/* A slot of a process with threads calls exit(), or a signal ends the
 * process. Stop the leader, end all threads, and let thread_done() end the
 * leader when the last thread is gone.
 */
	struct mproc *leader, *tmp;
	int r;

	leader = group_leader(rmp);
	if (leader->mp_flags & GROUP_EXIT)
		return;

	leader->mp_flags |= GROUP_EXIT;
	if (dump_core)
		leader->mp_flags |= GROUP_CORE;
	leader->mp_exitstatus = (char) exit_status;
	leader->mp_sigstatus = rmp->mp_sigstatus;

	if (!(leader->mp_flags & PROC_STOPPED)) {
		if ((r = sys_stop(leader->mp_endpoint)) != OK)
			panic("group_exit: sys_stop failed: %d", r);
		leader->mp_flags |= PROC_STOPPED;
	}

	for (tmp = &mproc[0]; tmp < &mproc[NR_PROCS]; tmp++) {
		if ((tmp->mp_flags & (IN_USE | THREAD)) == (IN_USE | THREAD) &&
		    tmp->mp_leader == leader - mproc)
			thread_end(tmp);
	}
}
