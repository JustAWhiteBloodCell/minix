/* This file contains the table used to map system call numbers onto the
 * routines that perform them.
 */

#define _TABLE

#include "pm.h"
#include <minix/callnr.h>
#include <signal.h>
#include "mproc.h"

#define CALL(n)	[((n) - PM_BASE)]

int (* const call_vec[NR_PM_CALLS])(void) = {
	CALL(PM_EXIT)		= do_exit,		/* _exit(2) */
	CALL(PM_FORK)		= do_fork,		/* fork(2) */
	CALL(PM_WAIT4)		= do_wait4,		/* wait4(2) */
	CALL(PM_GETPID)		= do_get,		/* get[p]pid(2) */
	CALL(PM_SETUID)		= do_set,		/* setuid(2) */
	CALL(PM_GETUID)		= do_get,		/* get[e]uid(2) */
	CALL(PM_STIME)		= do_stime,		/* stime(2) */
	CALL(PM_PTRACE)		= do_trace,		/* ptrace(2) */
	CALL(PM_SETGROUPS)	= do_set,		/* setgroups(2) */
	CALL(PM_GETGROUPS)	= do_get,		/* getgroups(2) */
	CALL(PM_KILL)		= do_kill,		/* kill(2) */
	CALL(PM_SETGID)		= do_set,		/* setgid(2) */
	CALL(PM_GETGID)		= do_get,		/* get[e]gid(2) */
	CALL(PM_EXEC)		= do_exec,		/* execve(2) */
	CALL(PM_SETSID)		= do_set,		/* setsid(2) */
	CALL(PM_GETPGRP)	= do_get,		/* getpgrp(2) */
	CALL(PM_ITIMER)		= do_itimer,		/* [gs]etitimer(2) */
	CALL(PM_GETMCONTEXT)	= do_getmcontext,	/* getmcontext(2) */
	CALL(PM_SETMCONTEXT)	= do_setmcontext,	/* setmcontext(2) */
	CALL(PM_SIGACTION)	= do_sigaction,		/* sigaction(2) */
	CALL(PM_SIGSUSPEND)	= do_sigsuspend,	/* sigsuspend(2) */
	CALL(PM_SIGTIMEDWAIT)	= do_sigtimedwait,	/* sigtimedwait(2) */
	CALL(PM_SIGALTSTACK)	= do_sigaltstack,	/* sigaltstack(2) */
	CALL(PM_RLIMIT)		= do_rlimit,		/* getrlimit(2) */
	CALL(PM_SETPGID)	= do_setpgid,		/* setpgid(2) */
	CALL(PM_GETPGID)	= do_get,		/* getpgid(2) */
	CALL(PM_JOB_ACCESS)	= do_job_access,	/* srv_job_access() */
	CALL(PM_SIGQUEUE)	= do_sigqueue,		/* sigqueueinfo(2) */
	CALL(PM_REAPER)		= do_reaper,		/* reaper (procctl(2)) */
	CALL(PM_SIGPENDING)	= do_sigpending,	/* sigpending(2) */
	CALL(PM_SIGPROCMASK)	= do_sigprocmask,	/* sigprocmask(2) */
	CALL(PM_SIGRETURN)	= do_sigreturn,		/* sigreturn(2) */
	CALL(PM_SYSUNAME)	= do_sysuname,		/* sysuname(2) */
	CALL(PM_GETPRIORITY)	= do_getsetpriority,	/* getpriority(2) */
	CALL(PM_SETPRIORITY)	= do_getsetpriority,	/* setpriority(2) */
	CALL(PM_GETTIMEOFDAY)	= do_time,		/* gettimeofday(2) */
	CALL(PM_SETEUID)	= do_set,		/* geteuid(2) */
	CALL(PM_SETEGID)	= do_set,		/* setegid(2) */
	CALL(PM_ISSETUGID)	= do_get,		/* issetugid */
	CALL(PM_GETSID)		= do_get,		/* getsid(2) */
	CALL(PM_CLOCK_GETRES)	= do_getres,		/* clock_getres(2) */
	CALL(PM_CLOCK_GETTIME)	= do_gettime,		/* clock_gettime(2) */
	CALL(PM_CLOCK_SETTIME)	= do_settime,		/* clock_settime(2) */
	CALL(PM_GETRUSAGE)	= do_getrusage,		/* getrusage(2) */
	CALL(PM_REBOOT)		= do_reboot,		/* reboot(2) */
	CALL(PM_SVRCTL)		= do_svrctl,		/* svrctl(2) */
	CALL(PM_SPROF)		= do_sprofile,		/* sprofile(2) */
	CALL(PM_PROCEVENTMASK)	= do_proceventmask,	/* proceventmask(2) */
	CALL(PM_SRV_FORK)	= do_srv_fork,		/* srv_fork(2) */
	CALL(PM_SRV_KILL)	= do_srv_kill,		/* srv_kill(2) */
	CALL(PM_EXEC_NEW)	= do_newexec,
	CALL(PM_EXEC_RESTART)	= do_execrestart,
	CALL(PM_GETEPINFO)	= do_getepinfo,		/* getepinfo(2) */
	CALL(PM_GETPROCNR)	= do_getprocnr,		/* getprocnr(2) */
	CALL(PM_GETSYSINFO)	= do_getsysinfo,	/* getsysinfo(2) */
	CALL(PM_SETTLS)		= do_settls,		/* _lwp_setprivate(2) */
	CALL(PM_THREAD_CREATE)	= do_thread_create,	/* _lwp_create(2) */
	CALL(PM_VM_EXIT_DONE)	= do_vm_exit_done,	/* from VM */
	CALL(PM_THREAD_EXIT)	= do_thread_exit,	/* _lwp_exit(2) */
	CALL(PM_THREAD_PARK)	= do_thread_park,	/* _lwp_park(2) */
	CALL(PM_THREAD_UNPARK)	= do_thread_unpark,	/* _lwp_unpark(2) */
	CALL(PM_THREAD_KILL)	= do_thread_kill,	/* _lwp_kill(2) */
	CALL(PM_THREAD_SELF)	= do_thread_self,	/* _lwp_self(2) */
	CALL(PM_THREAD_NAME)	= do_thread_name,	/* _lwp_setname(2) */
	CALL(PM_SCHED_YIELD)	= do_sched_yield	/* sched_yield(2) */
};
