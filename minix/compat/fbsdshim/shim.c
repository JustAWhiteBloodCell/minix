/*
 * The system call table of the FreeBSD shim (docs/freebsd-compat.md).
 *
 * The kernel sends each FreeBSD system call of the process to shim_entry
 * (entry.S), which calls shim_syscall(). A handler translates the call to
 * MINIX messages, which the shim sends itself, on the CPU and in the thread
 * of the caller. A call with no handler returns ENOSYS. FreeBSD also sends
 * SIGSYS for a call that it does not know; the shim does not, because a
 * call without a handler can be a call that FreeBSD has.
 *
 * The numbers are those of sys/kern/syscalls.master of FreeBSD 15.
 */
#include "shim.h"

#include "fbsd_syscall.h"

static int sys_nosys_quiet(struct shim_frame *f);

static const shim_handler_t table[FBSD_SYS_MAXSYSCALL] = {
	[FBSD_SYS_exit]	= sys_exit,
	[FBSD_SYS_getpid]	= sys_getpid,
	[FBSD_SYS_utrace]	= sys_utrace,
	[FBSD_SYS_getppid]	= sys_getppid,
	[FBSD_SYS_getuid]	= sys_getuid,
	[FBSD_SYS_geteuid]	= sys_geteuid,
	[FBSD_SYS_getgid]	= sys_getgid,
	[FBSD_SYS_getegid]	= sys_getegid,
	[FBSD_SYS_issetugid]	= sys_issetugid,
	[FBSD_SYS_thr_self]	= sys_thr_self,
	[FBSD_SYS_thr_kill]	= sys_thr_kill,
	[FBSD_SYS_kill]	= sys_kill,
	[FBSD_SYS_sigprocmask]	= sys_sigprocmask,
	[FBSD_SYS_sigaction]	= sys_sigaction,
	[FBSD_SYS_clock_gettime]	= sys_clock_gettime,
	[FBSD_SYS_gettimeofday]	= sys_gettimeofday,
	[FBSD_SYS_getrlimit]	= sys_getrlimit,
	[FBSD_SYS_sysarch]	= sys_sysarch,
	[FBSD_SYS_thr_new]	= sys_thr_new,
	[FBSD_SYS_thr_exit]	= sys_thr_exit,
	[FBSD_SYS_thr_set_name]	= sys_thr_set_name,
	[FBSD_SYS__umtx_op]	= sys_umtx_op,
	[FBSD_SYS_thr_suspend]	= sys_thr_suspend,
	[FBSD_SYS_thr_wake]	= sys_thr_wake,
	[FBSD_SYS_rtprio_thread] = sys_rtprio_thread,
	[FBSD_SYS_sigreturn]	= sys_sigreturn,
	[FBSD_SYS_sigaltstack]	= sys_sigaltstack,
	[FBSD_SYS_getcontext]	= sys_getcontext,
	[FBSD_SYS_setcontext]	= sys_setcontext,
	[FBSD_SYS_swapcontext]	= sys_swapcontext,
	[FBSD_SYS_cpuset_getaffinity] = sys_cpuset_getaffinity,
	[FBSD_SYS_mmap]	= sys_mmap,
	[FBSD_SYS_munmap]	= sys_munmap,
	[FBSD_SYS_mprotect]	= sys_mprotect,
	[FBSD_SYS_madvise]	= sys_advice,
	[FBSD_SYS_minherit]	= sys_advice,
	[FBSD_SYS_posix_fadvise]	= sys_advice,
	[FBSD_SYS_open]	= sys_open,
	[FBSD_SYS_openat]	= sys_openat,
	[FBSD_SYS_close]	= sys_close,
	[FBSD_SYS_read]	= sys_read,
	[FBSD_SYS_write]	= sys_write,
	[FBSD_SYS_pread]	= sys_pread,
	[FBSD_SYS_pwrite]	= sys_pwrite,
	[FBSD_SYS_readv]	= sys_readv,
	[FBSD_SYS_writev]	= sys_writev,
	[FBSD_SYS_lseek]	= sys_lseek,
	[FBSD_SYS_fstat]	= sys_fstat,
	[FBSD_SYS_fstatat]	= sys_fstatat,
	[FBSD_SYS_access]	= sys_access,
	[FBSD_SYS_faccessat]	= sys_faccessat,
	[FBSD_SYS_readlink]	= sys_readlink,
	[FBSD_SYS_readlinkat]	= sys_readlinkat,
	[FBSD_SYS_ioctl]	= sys_ioctl,
	[FBSD_SYS_fcntl]	= sys_fcntl,
	[FBSD_SYS_dup]	= sys_dup,
	[FBSD_SYS_dup2]	= sys_dup2,
	[FBSD_SYS_pipe2]	= sys_pipe2,
	[FBSD_SYS_getdirentries]	= sys_getdirentries,
	[FBSD_SYS_chdir]	= sys_chdir,
	[FBSD_SYS_fchdir]	= sys_fchdir,
	[FBSD_SYS_unlink]	= sys_unlink,
	[FBSD_SYS_unlinkat]	= sys_unlinkat,
	[FBSD_SYS_mkdir]	= sys_mkdir,
	[FBSD_SYS_mkdirat]	= sys_mkdirat,
	[FBSD_SYS_umask]	= sys_umask,
	[FBSD_SYS_posix_openpt] = sys_posix_openpt,
	[FBSD_SYS_kqueue]	= sys_kqueue,
	[FBSD_SYS_kqueuex]	= sys_kqueuex,
	[FBSD_SYS_kevent]	= sys_kevent,
	[FBSD_SYS_mknodat]	= sys_mknodat,
	[FBSD_SYS_mkfifoat]	= sys_mkfifoat,
	[FBSD_SYS_mkfifo]	= sys_mkfifo,
	[FBSD_SYS_eaccess]	= sys_eaccess,
	[FBSD_SYS_setuid]	= sys_setuid,
	[FBSD_SYS_seteuid]	= sys_seteuid,
	[FBSD_SYS_setgid]	= sys_setgid,
	[FBSD_SYS_setegid]	= sys_setegid,
	[FBSD_SYS_setresuid]	= sys_setresuid,
	[FBSD_SYS_setresgid]	= sys_setresgid,
	[FBSD_SYS_setgroups]	= sys_setgroups,
	[FBSD_SYS_setreuid]	= sys_setresuid,
	[FBSD_SYS_setregid]	= sys_setresgid,
	[FBSD_SYS___specialfd]	= sys___specialfd,
	[FBSD_SYS_inotify_add_watch_at] = sys_inotify_add_watch_at,
	[FBSD_SYS_inotify_rm_watch] = sys_inotify_rm_watch,
	[FBSD_SYS_getdtablesize]	= sys_getdtablesize,
	[FBSD_SYS_getresuid]	= sys_getresuid,
	[FBSD_SYS_getresgid]	= sys_getresgid,
	[FBSD_SYS_pathconf]	= sys_pathconf,
	[FBSD_SYS_lpathconf]	= sys_pathconf,
	[FBSD_SYS_fpathconf]	= sys_fpathconf,
	[FBSD_SYS___realpathat]	= sys___realpathat,
	[FBSD_SYS_chroot]	= sys_chroot,
	[FBSD_SYS_funlinkat]	= sys_funlinkat,
	[FBSD_SYS_flock]	= sys_flock,
	[FBSD_SYS_close_range]	= sys_close_range,
	[FBSD_SYS_posix_fallocate]	= sys_posix_fallocate,
	[FBSD_SYS_shm_open2]	= sys_shm_open2,
	[FBSD_SYS_shm_unlink]	= sys_shm_unlink,
	[FBSD_SYS_shmget]	= sys_shmget,
	[FBSD_SYS_shmat]	= sys_shmat,
	[FBSD_SYS_shmdt]	= sys_shmdt,
	[FBSD_SYS_shmctl]	= sys_shmctl,
	[FBSD_SYS_revoke]	= sys_revoke,
	[FBSD_SYS_getlogin]	= sys_getlogin,
	[FBSD_SYS_setlogin]	= sys_setlogin,
	[FBSD_SYS_pselect]	= sys_pselect,
	[FBSD_SYS_ppoll]	= sys_ppoll,
	[FBSD_SYS_sigtimedwait]	= sys_sigtimedwait,
	[FBSD_SYS_sigwaitinfo]	= sys_sigwaitinfo,
	[FBSD_SYS_sigwait]	= sys_sigwait,
	[FBSD_SYS_clock_getres]	= sys_clock_getres,
	[FBSD_SYS_clock_getcpuclockid2] = sys_clock_getcpuclockid2,
	[FBSD_SYS_setrlimit]	= sys_setrlimit,
	[FBSD_SYS_getrusage]	= sys_getrusage,
	[FBSD_SYS_sigqueue]	= sys_sigqueue,
	[FBSD_SYS_msync]	= sys_msync,
	[FBSD_SYS_mlockall]	= sys_mlockall,
	[FBSD_SYS_munlockall]	= sys_munlockall,
	[FBSD_SYS_wait6]	= sys_wait6,
	[FBSD_SYS_mlock]	= sys_mlock,
	[FBSD_SYS_munlock]	= sys_mlock,
	[FBSD_SYS_pdfork]	= sys_pdfork,
	[FBSD_SYS_pdgetpid]	= sys_pdgetpid,
	[FBSD_SYS_pdkill]	= sys_pdkill,
	[FBSD_SYS_socket]	= sys_socket,
	[FBSD_SYS_socketpair]	= sys_socketpair,
	[FBSD_SYS_bind]	= sys_bind,
	[FBSD_SYS_connect]	= sys_connect,
	[FBSD_SYS_listen]	= sys_listen,
	[FBSD_SYS_accept]	= sys_accept,
	[FBSD_SYS_accept4]	= sys_accept4,
	[FBSD_SYS_getsockname]	= sys_getsockname,
	[FBSD_SYS_getpeername]	= sys_getpeername,
	[FBSD_SYS_setsockopt]	= sys_setsockopt,
	[FBSD_SYS_getsockopt]	= sys_getsockopt,
	[FBSD_SYS_sendto]	= sys_sendto,
	[FBSD_SYS_recvfrom]	= sys_recvfrom,
	[FBSD_SYS_sendmsg]	= sys_sendmsg,
	[FBSD_SYS_recvmsg]	= sys_recvmsg,
	[FBSD_SYS_shutdown]	= sys_shutdown,
	[FBSD_SYS_statfs]	= sys_statfs,
	[FBSD_SYS_fstatfs]	= sys_fstatfs,
	[FBSD_SYS_getfsstat]	= sys_getfsstat,
	[FBSD_SYS_sendfile]	= sys_sendfile,
	[FBSD_SYS_copy_file_range]	= sys_copy_file_range,
	[FBSD_SYS_link]	= sys_link,
	[FBSD_SYS_linkat]	= sys_linkat,
	[FBSD_SYS_symlink]	= sys_symlink,
	[FBSD_SYS_symlinkat]	= sys_symlinkat,
	[FBSD_SYS_rename]	= sys_rename,
	[FBSD_SYS_renameat]	= sys_renameat,
	[FBSD_SYS_rmdir]	= sys_rmdir,
	[FBSD_SYS_chmod]	= sys_chmod,
	[FBSD_SYS_fchmodat]	= sys_fchmodat,
	[FBSD_SYS_fchmod]	= sys_fchmod,
	[FBSD_SYS_chown]	= sys_chown,
	[FBSD_SYS_lchown]	= sys_lchown,
	[FBSD_SYS_fchownat]	= sys_fchownat,
	[FBSD_SYS_fchown]	= sys_fchown,
	[FBSD_SYS_truncate]	= sys_truncate,
	[FBSD_SYS_ftruncate]	= sys_ftruncate,
	[FBSD_SYS_fsync]	= sys_fsync,
	[FBSD_SYS_sync]	= sys_sync,
	[FBSD_SYS_futimens]	= sys_futimens,
	[FBSD_SYS_utimensat]	= sys_utimensat,
	[FBSD_SYS_utimes]	= sys_utimes,
	[FBSD_SYS_lutimes]	= sys_lutimes,
	[FBSD_SYS_futimes]	= sys_futimes,
	[FBSD_SYS_fdatasync]	= sys_fsync,
	[FBSD_SYS___sysctl]	= sys_sysctl,
	[FBSD_SYS___sysctlbyname]	= sys_sysctlbyname,
	[FBSD_SYS_getrandom]	= sys_getrandom,
	[FBSD_SYS_fork]	= sys_fork,
	/* vfork: fork is a correct vfork; the child has its own copy. */
	[FBSD_SYS_vfork]	= sys_fork,
	[FBSD_SYS_rfork]	= sys_rfork,
	[FBSD_SYS_execve]	= sys_execve,
	[FBSD_SYS_wait4]	= sys_wait4,
	[FBSD_SYS_setsid]	= sys_setsid,
	[FBSD_SYS_setpgid]	= sys_setpgid,
	[FBSD_SYS_getpgrp]	= sys_getpgrp,
	[FBSD_SYS_getgroups]	= sys_getgroups,
	[FBSD_SYS_select]	= sys_select,
	[FBSD_SYS_poll]	= sys_poll,
	[FBSD_SYS_nanosleep]	= sys_nanosleep,
	[FBSD_SYS_clock_nanosleep]	= sys_clock_nanosleep,
	[FBSD_SYS_sigsuspend]	= sys_sigsuspend,
	[FBSD_SYS_sigpending]	= sys_sigpending,
	[FBSD_SYS_setitimer]	= sys_setitimer,
	[FBSD_SYS_getitimer]	= sys_getitimer,
	[FBSD_SYS_getpgid]	= sys_getpgid,
	[FBSD_SYS_getpriority]	= sys_getpriority,
	[FBSD_SYS_setpriority]	= sys_setpriority,
	[FBSD_SYS_getsid]	= sys_getsid,
	[FBSD_SYS_sched_yield]	= sys_sched_yield,
	[FBSD_SYS_sched_setparam] = sys_sched_setparam,
	[FBSD_SYS_sched_getparam] = sys_sched_getparam,
	[FBSD_SYS_sched_setscheduler] = sys_sched_setscheduler,
	[FBSD_SYS_sched_getscheduler] = sys_sched_getscheduler,
	[FBSD_SYS_sched_get_priority_max] = sys_sched_get_priority_max,
	[FBSD_SYS_sched_get_priority_min] = sys_sched_get_priority_min,
	[FBSD_SYS_sched_rr_get_interval] = sys_sched_rr_get_interval,
	[FBSD_SYS___getcwd]	= sys___getcwd,
	[FBSD_SYS_cap_enter]	= sys_nosys_quiet,
	[FBSD_SYS_cap_getmode]	= sys_nosys_quiet,
	[FBSD_SYS_cap_rights_limit] = sys_cap_rights_limit,
	[FBSD_SYS_cap_ioctls_limit] = sys_nosys_quiet,
	[FBSD_SYS_cap_fcntls_limit] = sys_nosys_quiet,
	[FBSD_SYS_sigfastblock]	= sys_nosys_quiet,
	[FBSD_SYS_procctl]	= sys_procctl,
	[FBSD_SYS_kenv]		= sys_kenv,
};

/* A call that the shim does not have, where the programs have a way
 * without it: ENOSYS without a message. sigfastblock: libthr then uses
 * sigprocmask; Capsicum (cap_*): the capsicum_helpers(3) of the programs
 * accept ENOSYS.
 */
static int
sys_nosys_quiet(struct shim_frame *f)
{
	(void) f;
	return FBSD_ENOSYS;
}

static int
dispatch(struct shim_frame *f)
{
#ifdef SHIM_TRACE
	shim_log_call(f);
#endif
	if (f->nr >= FBSD_SYS_MAXSYSCALL || table[f->nr] == NULL) {
		shim_log_nosys(f->nr);
		return FBSD_ENOSYS;
	}
#ifdef SHIM_TRACE
	{
		int r = table[f->nr](f);
		/* A new child has a different process ID. */
		if ((f->nr == FBSD_SYS_fork || f->nr == FBSD_SYS_vfork ||
		    f->nr == FBSD_SYS_pdfork || f->nr == FBSD_SYS_rfork) &&
		    r == 0 && f->result == 0)
			shim_trace_pid_cache = 0;
		shim_log_result(f, r);
		return r;
	}
#endif
	return table[f->nr](f);
}

void shim_syscall(struct shim_frame *f);

/* Run the FreeBSD system call in 'f'. Return 0, or a FreeBSD errno
 * value.
 */
static int
syscall_frame(struct shim_frame *f)
{
	struct shim_frame ind;
	int r;

	if (f->nr != FBSD_SYS_syscall && f->nr != FBSD_SYS___syscall)
		return dispatch(f);

	/* An indirect call: the number is the first argument, and each other
	 * argument moves up by one. The sixth comes from the stack, above the
	 * return address of the syscall(2) function.
	 */
	ind = *f;
	ind.nr = f->rdi;
	ind.rdi = f->rsi;
	ind.rsi = f->rdx;
	ind.rdx = f->r10;
	ind.r10 = f->r8;
	ind.r8 = f->r9;
	ind.r9 = *(const uint64_t *) (f->usp + 8);
	if (ind.nr == FBSD_SYS_syscall || ind.nr == FBSD_SYS___syscall)
		return FBSD_ENOSYS;
	r = dispatch(&ind);
	if (ind.nr == FBSD_SYS_sigreturn || ind.nr == FBSD_SYS_setcontext ||
	    ind.nr == FBSD_SYS_swapcontext) {
		/* The call loaded a new context into all of 'ind'. */
		ind.nr = f->nr;
		*f = ind;
		return r;
	}
	f->result = ind.result;
	f->result2 = ind.result2;
	return r;
}

/* The C entry of the shim (entry.S). Set the result registers in 'f': an
 * error is a FreeBSD errno value in %rax, with the carry flag set.
 */
void
shim_syscall(struct shim_frame *f)
{
	int r;

	f->result = 0;
	f->result2 = f->rdx;
	f->rflags &= ~(uint64_t) SHIM_RFLAGS_CF;
	shim_fault_init();
	shim_exec_path_init();
	if ((r = syscall_frame(f)) != 0) {
		f->result = r;
		f->rflags |= SHIM_RFLAGS_CF;
	} else
		f->rdx = f->result2;
}
