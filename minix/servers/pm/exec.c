/* This file handles the EXEC system call.  It performs the work as follows:
 *    - see if the permissions allow the file to be executed
 *    - read the header and extract the sizes
 *    - fetch the initial args and environment from the user space
 *    - allocate the memory for the new process
 *    - copy the initial stack from PM to the process
 *    - read in the text and data segments and copy to the process
 *    - take care of setuid and setgid bits
 *    - fix up 'mproc' table
 *    - tell kernel about EXEC
 *    - save offset to initial argc (for procfs)
 *
 * The entry points into this file are:
 *   do_exec:	 perform the EXEC system call
 *   do_newexec: handle PM part of exec call after VFS
 *   do_execrestart: finish the special exec call for RS
 *   exec_try: do the exec of a process after its threads end
 *   exec_restart: finish a regular exec call
 */

#include "pm.h"
#include <sys/stat.h>
#include <minix/callnr.h>
#include <minix/endpoint.h>
#include <minix/com.h>
#include <minix/vm.h>
#include <signal.h>
#include <libexec.h>
#include <assert.h>
#include <sys/ptrace.h>
#include "mproc.h"

#define ESCRIPT	(-2000)	/* Returned by read_header for a #! script. */
#define PTRSIZE	sizeof(char *) /* Size of pointers in argv[] and envp[]. */

/*===========================================================================*
 *				exec_tell_vfs				     *
 *===========================================================================*/
static void
exec_tell_vfs(struct mproc *rmp, const mess_lc_pm_exec *req, int flags)
{
/* Forward the exec call 'req' of 'rmp' to VFS. */
	message m;

	memset(&m, 0, sizeof(m));
	m.m_type = VFS_PM_EXEC;
	m.m_pm_vfs_exec.endpt = rmp->mp_endpoint;
	m.m_pm_vfs_exec.path = req->name;
	m.m_pm_vfs_exec.path_len = req->namelen;
	m.m_pm_vfs_exec.frame = req->frame;
	m.m_pm_vfs_exec.frame_len = req->framelen;
	m.m_pm_vfs_exec.ps_str = req->ps_str;
	m.m_pm_vfs_exec.flags = flags;

	tell_vfs(rmp, &m);
}

int
do_exec(void)
{
/* Perform the execve(2) call. In a process with threads, the threads must
 * end first: VFS checks the executable (VFS_EXEC_CHECK), so that an error
 * goes to the caller while the threads still run. Then PM ends the threads
 * and takes the leader out of its call (EXEC_WAIT, exec_try()), and does
 * the exec in the leader slot: the leader slot is the process. The address
 * space is the same for all threads, so the addresses of the call are valid
 * for the leader.
 */
	struct mproc *leader;

	leader = group_leader(mp);
	if (leader->mp_threads > 0) {
		if (leader->mp_flags & (EXEC_WAIT | GROUP_EXIT))
			return EBUSY;
		leader->mp_exec_req = m_in.m_lc_pm_exec;
		leader->mp_exec_caller = (int) (mp - mproc);
		leader->mp_exec_check = TRUE;
		leader->mp_exec_ready = (mp == leader);
		leader->mp_flags |= EXEC_WAIT;
		exec_tell_vfs(mp, &leader->mp_exec_req, VFS_EXEC_CHECK);
		return SUSPEND;
	}

	exec_tell_vfs(mp, &m_in.m_lc_pm_exec, 0);

	/* Do not reply */
	return SUSPEND;
}

/*===========================================================================*
 *				exec_try				     *
 *===========================================================================*/
void
exec_try(struct mproc *rmp)
{
/* Leader 'rmp' waits to exec (EXEC_WAIT). Take the leader out of its call
 * if another thread called exec, and do the exec when the last thread is
 * gone. Call this function again when the state of the leader changes: a
 * reply of VFS, a thread that is gone, the end of a delay call.
 */
	if ((rmp->mp_flags & (IN_USE | EXEC_WAIT | EXITING | GROUP_EXIT)) !=
	    (IN_USE | EXEC_WAIT) || rmp->mp_exec_check)
		return;
	if (rmp->mp_flags & (VFS_CALL | EVENT_CALL | DELAY_CALL))
		return;

	if (!rmp->mp_exec_ready) {
		if (rmp->mp_flags & PM_SUSPENDED) {
			/* The call waits in PM: end it without a reply. */
			wait_cancel(rmp);
			rmp->mp_flags &= ~PM_SUSPENDED;
			rmp->mp_exec_ready = TRUE;
		} else if (unpause(rmp, FALSE)) {
			/* VFS has ended the call of the leader (EINTR), and
			 * the leader is stopped. The exec is a new VFS call:
			 * clear UNPAUSED, as a resume does. The leader stays
			 * stopped until restart_sigs() after the exec.
			 */
			rmp->mp_flags &= ~UNPAUSED;
			rmp->mp_exec_ready = TRUE;
		} else {
			return;	/* wait for VFS or for the delay call */
		}
	}

	if (rmp->mp_threads == 0)
		exec_tell_vfs(rmp, &rmp->mp_exec_req, 0);
}

/*===========================================================================*
 *				do_newexec				     *
 *===========================================================================*/
int do_newexec(void)
{
	int proc_e, proc_n, allow_setuid;
	vir_bytes ptr;
	struct mproc *rmp;
	struct exec_info args;
	int r;

	if (who_e != VFS_PROC_NR && who_e != RS_PROC_NR)
		return EPERM;

	proc_e= m_in.m_lexec_pm_exec_new.endpt;
	if (pm_isokendpt(proc_e, &proc_n) != OK) {
		panic("do_newexec: got bad endpoint: %d", proc_e);
	}
	rmp= &mproc[proc_n];
	ptr= m_in.m_lexec_pm_exec_new.ptr;
	r= sys_datacopy(who_e, ptr, SELF, (vir_bytes)&args, sizeof(args));
	if (r != OK)
		panic("do_newexec: sys_datacopy failed: %d", r);

	allow_setuid = 0;	/* Do not allow setuid execution */
	rmp->mp_flags &= ~TAINTED;	/* By default not tainted */

	if (rmp->mp_tracer == NO_TRACER) {
		/* Okay, setuid execution is allowed */
		allow_setuid = 1;
	}

	if (allow_setuid && args.allow_setuid) {
		rmp->mp_effuid = args.new_uid;
		rmp->mp_effgid = args.new_gid;
	}

	/* Always update the saved user and group ID at this point. */
	rmp->mp_svuid = rmp->mp_effuid;
	rmp->mp_svgid = rmp->mp_effgid;

	/* A process is considered 'tainted' when it's executing with
	 * setuid or setgid bit set, or when the real{u,g}id doesn't
	 * match the eff{u,g}id, respectively. */
	if (allow_setuid && args.allow_setuid) {
		/* Program has setuid and/or setgid bits set */
		rmp->mp_flags |= TAINTED;
	} else if (rmp->mp_effuid != rmp->mp_realuid ||
		   rmp->mp_effgid != rmp->mp_realgid) {
		rmp->mp_flags |= TAINTED;
	}

	/* System will save command line for debugging, ps(1) output, etc. */
	strncpy(rmp->mp_name, args.progname, PROC_NAME_LEN-1);
	rmp->mp_name[PROC_NAME_LEN-1] = '\0';

	/* Save offset to initial argc (for procfs) */
	rmp->mp_frame_addr = (vir_bytes) args.stack_high - args.frame_len;
	rmp->mp_frame_len = args.frame_len;

	/* A FreeBSD program has a shim (docs/freebsd-compat.md). */
	rmp->mp_shim = args.shim;

	/* Kill process if something goes wrong after this point. */
	rmp->mp_flags |= PARTIAL_EXEC;

	mp->mp_reply.m_pm_lexec_exec_new.suid = (allow_setuid && args.allow_setuid);

	return r;
}

/*===========================================================================*
 *				do_execrestart				     *
 *===========================================================================*/
int do_execrestart(void)
{
	int proc_e, proc_n, result;
	struct mproc *rmp;
	vir_bytes pc, ps_str;

	if (who_e != RS_PROC_NR)
		return EPERM;

	proc_e = m_in.m_rs_pm_exec_restart.endpt;
	if (pm_isokendpt(proc_e, &proc_n) != OK) {
		panic("do_execrestart: got bad endpoint: %d", proc_e);
	}
	rmp = &mproc[proc_n];
	result = m_in.m_rs_pm_exec_restart.result;
	pc = m_in.m_rs_pm_exec_restart.pc;
	ps_str = m_in.m_rs_pm_exec_restart.ps_str;

	exec_restart(rmp, result, pc, rmp->mp_frame_addr, ps_str);

	return OK;
}

/*===========================================================================*
 *				exec_restart				     *
 *===========================================================================*/
void exec_restart(struct mproc *rmp, int result, vir_bytes pc, vir_bytes sp,
       vir_bytes ps_str)
{
	struct mproc *leader, *tmp;
	int r, sn;

	leader = group_leader(rmp);
	if ((leader->mp_flags & EXEC_WAIT) && leader->mp_exec_check) {
		/* VFS has checked the executable for the slot that called
		 * exec. On an error, the threads continue.
		 */
		leader->mp_exec_check = FALSE;
		if (result != OK) {
			leader->mp_flags &= ~EXEC_WAIT;
			reply(rmp-mproc, result);
			return;
		}
		FOR_EACH_PROC(tmp) {
			if ((tmp->mp_flags & (IN_USE | THREAD)) ==
			    (IN_USE | THREAD) && tmp->mp_leader == leader - mproc)
				thread_end(tmp);
		}
		exec_try(leader);
		return;
	}
	if (rmp->mp_flags & EXEC_WAIT) {
		rmp->mp_flags &= ~EXEC_WAIT;
		if (result != OK && rmp->mp_exec_caller != rmp - mproc) {
			/* The thread that called exec is gone. */
			sys_kill(rmp->mp_endpoint, SIGKILL);
			return;
		}
	}

	if (result != OK)
	{
		if (rmp->mp_flags & PARTIAL_EXEC)
		{
			/* Use SIGKILL to signal that something went wrong */
			sys_kill(rmp->mp_endpoint, SIGKILL);
			return;
		}
		reply(rmp-mproc, result);
		return;
	}

	rmp->mp_flags &= ~PARTIAL_EXEC;
	rmp->mp_execed = TRUE;

	/* Fix 'mproc' fields, tell kernel that exec is done, reset caught
	 * sigs.
	 */
	rmp->mp_sigaltstack.ss_sp = NULL;
	rmp->mp_sigaltstack.ss_size = 0;
	rmp->mp_sigaltstack.ss_flags = SS_DISABLE;
	for (sn = 1; sn < _NSIG; sn++) {
		if (sigismember(&rmp->mp_catch, sn)) {
			sigdelset(&rmp->mp_catch, sn);
			rmp->mp_sigact[sn].sa_handler = SIG_DFL;
			sigemptyset(&rmp->mp_sigact[sn].sa_mask);
		}
	}

	/* Cause a signal if this process is traced.
	 * Do this before making the process runnable again!
	 */
	if (rmp->mp_tracer != NO_TRACER && !(rmp->mp_trace_flags & TO_NOEXEC))
	{
		sn = (rmp->mp_trace_flags & TO_ALTEXEC) ? SIGSTOP : SIGTRAP;

		check_sig(rmp->mp_pid, sn, FALSE /* ksig */);
	}

	/* Call kernel to exec with SP and PC set by VFS. The start function of
	 * a FreeBSD program gets the stack pointer in its argument register,
	 * not the address of ps_strings (the kernel puts ps_str there).
	 */
	if (rmp->mp_shim != 0)
		ps_str = sp;
	r = sys_exec(rmp->mp_endpoint, sp, (vir_bytes)rmp->mp_name, pc, ps_str,
	    0, rmp->mp_shim);
	if (r != OK) panic("sys_exec failed: %d", r);
}

