/* Kernel threads. A process is a group of slots: the leader and its threads.
 * All slots of a group share the address space (VM), the file descriptors
 * (VFS), the PID and the signal actions. See docs/kernel-threads.md.
 *
 * The entry points into this file are:
 *   do_thread_create:	make a thread in the process of the caller
 *   do_thread_exit:	end the calling thread
 *   do_thread_park:	wait until another thread unparks the caller
 *   do_thread_unpark:	let parked threads continue
 *   do_thread_kill:	send a signal to one thread
 *   do_thread_self:	give the thread ID of the caller
 *   do_thread_name:	set or get the name of a thread
 *   do_sched_yield:	let other threads and processes run
 *   wait_cancel:	stop the time-out of a park or a sigtimedwait
 *   wait_ticks:	change a time-out to clock ticks
 *   thread_call:	tell how to do a PM call from a thread
 *   thread_end:	start to end a thread slot
 *   thread_done:	release a thread slot after its exit
 *   group_exit:	end all threads of a process, then the process
 */

#include "pm.h"
#include <assert.h>
#include <limits.h>
#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/vm.h>
#include <signal.h>
#include <string.h>
#include <time.h>
#include "mproc.h"

/* The most thread IDs that one PM_THREAD_UNPARK call accepts. */
#define UNPARK_MAX	64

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
static int
thread_create(void)
{
/* Make a thread in the process of the caller. The thread starts at 'entry'
 * with stack pointer 'stack' and TLS base 'tls'. The reply
 * comes when VFS knows the thread; the reply value is the endpoint of the
 * thread, which is also the thread ID. If 'lid' is not 0, PM writes the ID
 * there before the thread runs, as the NetBSD kernel does. A thread of VFS
 * starts at once: VFS waits for this reply, thus it cannot receive the
 * request of PM, and it records its own threads. A thread of PM or VM also starts
 * at once: PM does not call VFS as a process, and VM makes no calls to VFS.
 */
	struct mproc *leader, *rmc;
	endpoint_t ep;
	vir_bytes lid;
	message m;
	int slot, r;

	leader = group_leader(mp);
	if (leader->mp_flags & GROUP_EXIT)
		return EAGAIN;

	if ((slot = get_free_slot(mp)) < 0)
		return EAGAIN;

	/* Check the ID address now: PM may not fail after vm_thread(). */
	lid = m_in.m_lc_pm_thread.lid;
	ep = 0;
	if (lid != 0 && (r = sys_datacopy(SELF, (vir_bytes) &ep, who_e, lid,
	    sizeof(ep))) != OK)
		return r;

	if ((r = vm_thread(mp->mp_endpoint, slot, &ep)) != OK)
		return r;

	/* PM may not fail after vm_thread(): VM has called sys_fork(). */
	rmc = &mproc[slot];
	slot_use(slot);
	*rmc = *leader;
	groupset_ref(rmc->mp_groupset);
	/* A thread of a system process is a system process: the kernel gives
	 * it a copy of the privileges of the process (see vm_thread()).
	 */
	rmc->mp_flags = IN_USE | THREAD |
	    (leader->mp_flags & (TAINTED | PRIV_PROC));
	rmc->mp_endpoint = ep;
	rmc->mp_busy = FALSE;
	rmc->mp_leader = (int) (leader - mproc);
	rmc->mp_parent = rmc->mp_leader;
	rmc->mp_reaper = FALSE;
	rmc->mp_creator = who_p;
	rmc->mp_threads = 0;
	rmc->mp_eventsub = NO_EVENTSUB;
	rmc->mp_tracer = NO_TRACER;
	rmc->mp_sigaltstack.ss_sp = NULL;	/* a new thread has no */
	rmc->mp_sigaltstack.ss_size = 0;	/* alternate signal stack */
	rmc->mp_sigaltstack.ss_flags = SS_DISABLE;
	rmc->mp_trace_flags = 0;
	rmc->mp_sigmask = mp->mp_sigmask;
	rmc->mp_sigcount = 0;	/* VFS starts at 0 for the slot too */
	sigemptyset(&rmc->mp_sigpending);
	sigemptyset(&rmc->mp_ksigpending);
	sigemptyset(&rmc->mp_sigtrace);
	rmc->mp_child_utime = 0;
	rmc->mp_child_stime = 0;
	rmc->mp_exitstatus = 0;
	rmc->mp_sigstatus = 0;
	memset(rmc->mp_interval, 0, sizeof(rmc->mp_interval));
	rmc->mp_started = getticks();
	init_timer(&rmc->mp_timer);
	init_timer(&rmc->mp_wait_timer);
	leader->mp_threads++;

	/* The thread can read its ID as soon as it runs. Another thread of
	 * the process can unmap the page meanwhile: then the caller writes
	 * the ID when the call returns.
	 */
	if (lid != 0)
		(void) sys_datacopy(SELF, (vir_bytes) &ep, who_e, lid,
		    sizeof(ep));

	/* The thread waits in the receive of the call of its creator (a copy
	 * of the state of the creator) until thread_exec() sets its
	 * registers.
	 */
	rmc->mp_thread_start = m_in.m_lc_pm_thread;

	if (leader->mp_endpoint == VFS_PROC_NR ||
	    leader->mp_endpoint == PM_PROC_NR ||
	    leader->mp_endpoint == VM_PROC_NR) {
		assert(rmc->mp_flags & PRIV_PROC);
		thread_exec(rmc);
		sched_start_thread(rmc);
		/* VM does not wait for a reply: it handles VM_THREAD. */
		return leader->mp_endpoint == VM_PROC_NR ? SUSPEND : ep;
	}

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
 *				do_thread_create			     *
 *===========================================================================*/
int
do_thread_create(void)
{
/* Make a thread. The caller has the PM lock in exclusive mode: the slot that
 * get_free_slot() gives stays free until VM made the thread, thus two thread
 * creations must not overlap. A count shows an overlap at once, also when the
 * two creations do not get the same slot.
 */
  static volatile int creating;
  int r;

  if (__sync_fetch_and_add(&creating, 1) != 0)
	panic("PM: two thread creations at the same time");
  r = thread_create();
  __sync_fetch_and_sub(&creating, 1);
  return r;
}

/*===========================================================================*
 *				thread_make_pm				     *
 *===========================================================================*/
int
thread_make_pm(const mess_lc_pm_thread *ts)
{
/* Make a thread of PM itself (srv_threads_start()): PM cannot send a call to
 * itself. Only the leader calls this function, when it handles no call.
 */
	int r;

	/* The threads that started already handle calls, also calls that
	 * make threads: take the lock as they do.
	 */
	srv_lock_exclusive(&pm_lock);
	who_e = PM_PROC_NR;
	who_p = _ENDPOINT_P(PM_PROC_NR);
	mp = &mproc[who_p];
	m_in.m_lc_pm_thread = *ts;
	r = do_thread_create();
	srv_unlock(&pm_lock);
	return r;
}

/*===========================================================================*
 *				thread_exec				     *
 *===========================================================================*/
void
thread_exec(struct mproc *rmp)
{
/* Set the registers and the TLS base of the new thread 'rmp', and let it
 * run. A thread that calls VFS runs only after VFS knows it (the reply to
 * VFS_PM_THREAD): VFS ignores a request from an endpoint that it does not
 * know, and the thread would then wait for the reply for ever. A thread of
 * a service that the kernel schedules has a quantum from sys_fork(), thus
 * sys_exec() is what holds it back. The ps_str value of sys_exec() goes
 * into the argument register of the architecture. sys_exec() also sets the
 * TLS base: an idle CPU can run the thread as soon as sys_exec() makes it
 * runnable, before a further kernel call from PM.
 */
	mess_lc_pm_thread *ts = &rmp->mp_thread_start;
	int r;

	if ((r = sys_exec(rmp->mp_endpoint, ts->stack,
	    (vir_bytes) rmp->mp_name, ts->entry, ts->arg, ts->tls,
	    group_leader(rmp)->mp_shim)) != OK)
		panic("thread_exec: sys_exec failed: %d", r);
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

	/* The leader slot stays, but its thread has ended and takes no more
	 * signals: a signal for the process goes to a different thread, or
	 * stays pending. Without this, a caught signal ends the call with
	 * EINTR, and the ended thread runs again.
	 */
	sigfillset(&mp->mp_sigmask);
	sigdelset(&mp->mp_sigmask, SIGKILL);
	sigdelset(&mp->mp_sigmask, SIGSTOP);
	mp->mp_flags |= THREAD_WAIT;
	return SUSPEND;
}

/*===========================================================================*
 *				thread_call				     *
 *===========================================================================*/
int
thread_call(int nr)
{
/* Tell how PM does call 'nr' for a thread: THREAD_CALL_SELF for the
 * thread itself, THREAD_CALL_LEADER for the leader (the call changes state
 * of the process), or THREAD_CALL_NO if threads cannot do the call yet.
 */

	switch (nr) {
	case PM_ITIMER:
		return THREAD_CALL_LEADER;
	case PM_PTRACE:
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
 * then exit_restart() calls thread_done(). If VFS or VM works on the thread, end
 * it after that.
 */
	message m;
	int r;

	assert(rmp->mp_flags & THREAD);

	if (rmp->mp_flags & EXITING)
		return;

	/* A thread that parks or waits for a signal can have a time-out. The
	 * timer must leave the timer list before the slot is free: a new
	 * process or thread in the slot calls init_timer() on it.
	 */
	wait_cancel(rmp);

	if (!(rmp->mp_flags & PROC_STOPPED)) {
		if ((r = sys_stop(rmp->mp_endpoint)) != OK)
			panic("thread_end: sys_stop failed: %d", r);
		rmp->mp_flags &= ~DELAY_CALL;	/* the stop is not delayed */
		rmp->mp_flags |= PROC_STOPPED;
	}

	if (call_pending(rmp)) {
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
	FOR_EACH_PROC(tmp) {
		if ((tmp->mp_flags & (IN_USE | VFS_CALL)) == (IN_USE | VFS_CALL)
		    && tmp->mp_creator == rmp - mproc)
			tmp->mp_flags |= NEW_PARENT;
	}

	rmp->mp_pid = 0;
	rmp->mp_flags = 0;
	slot_free((int) (rmp - mproc));

	if (leader->mp_threads > 0)
		return;

	if (leader->mp_flags & GROUP_EXIT) {
		/* Exit after a call of the leader: see restart_sigs(). */
		if (!call_pending(leader))
			exit_proc(leader, leader->mp_exitstatus,
			    !!(leader->mp_flags & GROUP_CORE));
	} else if (leader->mp_flags & THREAD_WAIT) {
		exit_proc(leader, 0, FALSE /*dump_core*/);
	} else if (leader->mp_flags & EXEC_WAIT) {
		exec_try(leader);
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
	leader->mp_exitstatus = (unsigned char) exit_status;
	leader->mp_sigstatus = rmp->mp_sigstatus;

	if (!(leader->mp_flags & PROC_STOPPED)) {
		if ((r = sys_stop(leader->mp_endpoint)) != OK)
			panic("group_exit: sys_stop failed: %d", r);
		leader->mp_flags &= ~DELAY_CALL; /* the stop is not delayed */
		leader->mp_flags |= PROC_STOPPED;
	}

	FOR_EACH_PROC(tmp) {
		if ((tmp->mp_flags & (IN_USE | THREAD)) == (IN_USE | THREAD) &&
		    tmp->mp_leader == leader - mproc)
			thread_end(tmp);
	}
}

/*===========================================================================*
 *				group_thread				     *
 *===========================================================================*/
struct mproc *
group_thread(int lwp)
{
/* Return the slot of thread 'lwp' in the process of the caller, or NULL if
 * the process has no such thread. Thread ID 0 is the caller.
 */
	struct mproc *rmp;
	int slot;

	if (lwp == 0)
		return mp;

	if (pm_isokendpt(lwp, &slot) != OK)
		return NULL;

	rmp = &mproc[slot];
	if ((rmp->mp_flags & (IN_USE | EXITING)) != IN_USE ||
	    group_leader(rmp) != group_leader(mp))
		return NULL;

	return rmp;
}

/*===========================================================================*
 *				wait_timeout				     *
 *===========================================================================*/
void
wait_timeout(int slot)
{
/* The time-out of a park or a sigtimedwait has come. */
	struct mproc *rmp;

	rmp = &mproc[slot];
	if (rmp->mp_flags & PARKED) {
		rmp->mp_flags &= ~PARKED;
		reply(slot, ETIMEDOUT);
	} else if (rmp->mp_flags & SIGWAITING) {
		rmp->mp_flags &= ~SIGWAITING;
		reply(slot, EAGAIN);
	}
}

/*===========================================================================*
 *				wait_cancel				     *
 *===========================================================================*/
void
wait_cancel(struct mproc *rmp)
{
/* Stop the time-out of a park or a sigtimedwait. Call this when the wait ends
 * for a different cause: an unpark, a signal or an exit.
 */

	if (tmr_is_set(&rmp->mp_wait_timer))
		cancel_timer(&rmp->mp_wait_timer);
}

/*===========================================================================*
 *				wait_ticks				     *
 *===========================================================================*/
int
wait_ticks(int64_t sec, long nsec, int abstime, int clock_id, clock_t *ticksp)
{
/* Change a time-out to a number of clock ticks from now. With 'abstime', the
 * time-out is a time of clock 'clock_id'; else it is an interval. Return
 * ETIMEDOUT if the time-out has already come.
 */
	uint64_t uptime, realtime, now;
	time_t boottime;
	int64_t ticks;
	int r;

	if (sec < 0 || nsec < 0 || nsec >= 1000000000L)
		return EINVAL;

	/* Round up: the thread must not continue before the time-out. */
	ticks = sec * system_hz +
	    ((int64_t) nsec * system_hz + 999999999) / 1000000000;

	if (abstime) {
		/* Use the same clocks as clock_gettime(2): see time.c. */
		if ((r = getuptime64(&uptime, &realtime, &boottime)) != OK)
			panic("wait_ticks: getuptime failed: %d", r);

		switch (clock_id) {
		case CLOCK_REALTIME:	now = realtime; break;
		case CLOCK_MONOTONIC:	now = uptime;	break;
		default:		return EINVAL;
		}

		ticks -= (int64_t) boottime * system_hz + (int64_t) now;
	} else {
		/* The timer ends at a tick, and the call came at some time
		 * in the current tick: one more tick makes sure that the
		 * time-out does not end early. An absolute time-out counts
		 * from the start of the current tick, so it needs no more.
		 */
		ticks++;
	}

	if (ticks <= 0)
		return ETIMEDOUT;
	if (ticks > INT_MAX)
		ticks = INT_MAX;

	*ticksp = (clock_t) ticks;
	return OK;
}

/*===========================================================================*
 *				unpark					     *
 *===========================================================================*/
static void
unpark(struct mproc *rmp, int wakeup)
{
/* Let thread 'rmp' continue from a park. If it is not parked, its next park
 * returns at once, but not for a wake-up. A wake-up interrupts the call of
 * the thread with EINTR, as pthread_cancel(3) needs: a park, a
 * sigtimedwait(2), or a call that waits in VFS or in a process event
 * subscriber, for example read(2) or semop(2).
 */

	if (rmp->mp_flags & PARKED) {
		wait_cancel(rmp);
		rmp->mp_flags &= ~PARKED;
		reply((int) (rmp - mproc), wakeup ? EINTR : OK);
	} else if (wakeup && (rmp->mp_flags & SIGWAITING)) {
		wait_cancel(rmp);
		rmp->mp_flags &= ~SIGWAITING;
		reply((int) (rmp - mproc), EINTR);
	} else if (!wakeup) {
		rmp->mp_flags |= UNPARKED;
	} else if (rmp != mp) {
		thread_wakeup(rmp);
	}
}

/*===========================================================================*
 *				do_thread_park				     *
 *===========================================================================*/
int
do_thread_park(void)
{
/* Wait until another thread unparks the caller, a signal comes, or the
 * time-out comes. First unpark the thread in 'unpark', if it is not 0: the
 * two steps are one atomic operation. Return EALREADY if an unpark came
 * before this call.
 */
	struct mproc *rmp;
	clock_t ticks;
	int r;

	if (m_in.m_lc_pm_park.unpark != 0) {
		if ((rmp = group_thread(m_in.m_lc_pm_park.unpark)) == NULL)
			return ESRCH;
		unpark(rmp, FALSE /*wakeup*/);
	}

	if (mp->mp_flags & UNPARKED) {
		mp->mp_flags &= ~UNPARKED;
		return EALREADY;
	}

	if (m_in.m_lc_pm_park.flags & PM_PARK_TIMEOUT) {
		if ((r = wait_ticks(m_in.m_lc_pm_park.sec,
		    m_in.m_lc_pm_park.nsec,
		    m_in.m_lc_pm_park.flags & PM_PARK_ABSTIME,
		    m_in.m_lc_pm_park.clock_id, &ticks)) != OK)
			return r;
		set_timer(&mp->mp_wait_timer, ticks, wait_timeout, who_p);
	}

	mp->mp_flags |= PARKED;
	return SUSPEND;
}

/*===========================================================================*
 *				do_thread_unpark			     *
 *===========================================================================*/
int
do_thread_unpark(void)
{
/* Unpark one thread, or the threads in an array. With 'addr' 0 and 'count'
 * 0, give the most thread IDs that one call accepts. An ID that is not a
 * thread of the process is an error for one thread, and ignored in an
 * array.
 */
	struct mproc *rmp;
	int lwps[UNPARK_MAX];
	int i, r, wakeup;
	size_t count;

	wakeup = !!(m_in.m_lc_pm_lwp.flags & PM_UNPARK_WAKEUP);

	if (m_in.m_lc_pm_lwp.addr == 0) {
		if (m_in.m_lc_pm_lwp.count == 0 && m_in.m_lc_pm_lwp.lwp == 0)
			return UNPARK_MAX;
		if ((rmp = group_thread(m_in.m_lc_pm_lwp.lwp)) == NULL)
			return ESRCH;
		/* The caller runs: it does not wait in a call. */
		if (wakeup && rmp == mp)
			return ENODEV;
		unpark(rmp, wakeup);
		return OK;
	}

	count = m_in.m_lc_pm_lwp.count;
	if (count > UNPARK_MAX)
		return EINVAL;

	if ((r = sys_datacopy(who_e, m_in.m_lc_pm_lwp.addr, SELF,
	    (vir_bytes) lwps, count * sizeof(lwps[0]))) != OK)
		return r;

	for (i = 0; i < (int) count; i++) {
		if ((rmp = group_thread(lwps[i])) != NULL)
			unpark(rmp, wakeup);
	}

	return OK;
}

/*===========================================================================*
 *				do_thread_kill				     *
 *===========================================================================*/
int
do_thread_kill(void)
{
/* Send a signal to one thread of the process of the caller. Signal 0 only
 * checks that the thread exists.
 */
	struct mproc *rmp;
	int sig;

	sig = m_in.m_lc_pm_lwp.sig;
	if (sig < 0 || sig >= _NSIG)
		return EINVAL;

	if ((rmp = group_thread(m_in.m_lc_pm_lwp.lwp)) == NULL)
		return ESRCH;

	if (group_leader(rmp)->mp_flags & GROUP_EXIT)
		return ESRCH;

	if (sig != 0)
		sig_proc(rmp, sig, TRUE /*trace*/, FALSE /*ksig*/);

	/* The signal can end the caller. Then the caller gets no reply. */
	if (!(mp->mp_flags & IN_USE) || (mp->mp_flags & EXITING) ||
	    (group_leader(mp)->mp_flags & GROUP_EXIT))
		return SUSPEND;

	return OK;
}

/*===========================================================================*
 *				do_thread_self				     *
 *===========================================================================*/
int
do_thread_self(void)
{
/* Give the thread ID of the caller: its endpoint. */

	return mp->mp_endpoint;
}

/*===========================================================================*
 *				do_thread_name				     *
 *===========================================================================*/
int
do_thread_name(void)
{
/* Set or get the name of a thread of the process of the caller. The name is
 * also the name of the slot in the process list of PM.
 */
	struct mproc *rmp;
	char name[PROC_NAME_LEN];
	size_t len;
	int r;

	if ((rmp = group_thread(m_in.m_lc_pm_lwp.lwp)) == NULL)
		return ESRCH;

	len = m_in.m_lc_pm_lwp.count;

	if (m_in.m_lc_pm_lwp.flags & PM_NAME_SET) {
		if (len > sizeof(name) - 1)
			len = sizeof(name) - 1;
		if ((r = sys_datacopy(who_e, m_in.m_lc_pm_lwp.addr, SELF,
		    (vir_bytes) name, len)) != OK)
			return r;
		name[len] = '\0';
		strlcpy(rmp->mp_name, name, sizeof(rmp->mp_name));
		return OK;
	}

	if (len == 0)
		return EINVAL;
	if (len > strlen(rmp->mp_name) + 1)
		len = strlen(rmp->mp_name) + 1;
	strlcpy(name, rmp->mp_name, len);
	return sys_datacopy(SELF, (vir_bytes) name, who_e,
	    m_in.m_lc_pm_lwp.addr, len);
}

/*===========================================================================*
 *				do_sched_yield				     *
 *===========================================================================*/
int
do_sched_yield(void)
{
/* Let other processes and threads run. The caller blocks for the PM call,
 * and the kernel puts it at the end of its run queue when the reply comes.
 */

	return OK;
}
