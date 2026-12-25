/* The FreeBSD shim (docs/freebsd-compat.md). */
#ifndef FBSDSHIM_H
#define FBSDSHIM_H

#include <sys/types.h>
#include <stdint.h>
#include <string.h>
#include <minix/ipc.h>

/* The registers of a FreeBSD system call, as entry.S saves them. A handler
 * sets 'result' (and 'result2' for a second result, which goes to %rdx) and
 * returns 0, or returns a FreeBSD errno value. As on FreeBSD, %rdx keeps its
 * value if the call has no second result.
 */
#include "shim_asm.h"

struct shim_frame {
	uint64_t result;	/* %rax at the return */
	uint64_t nr;		/* the call number */
	uint64_t rdi, rsi, rdx, r10, r8, r9;	/* the arguments */
	uint64_t usp;		/* the stack pointer of the program */
	uint64_t result2;	/* the second result */
	/* The other registers of the program. The shim returns with all of
	 * them, thus a call can change the context of the program
	 * (setcontext, sigreturn).
	 */
	uint64_t r15, r14, r13, r12, rbp, rbx;
	uint64_t rflags;
	uint64_t rip;		/* the return address */
};

#define SHIM_RFLAGS_CF	0x1	/* the carry flag tells an error */

typedef int (*shim_handler_t)(struct shim_frame *f);

/* Flags of open(2). */
#define FBSD_O_RDWR		0x0002
#define FBSD_O_NOFOLLOW		0x0100
#define FBSD_O_CREAT		0x0200
#define FBSD_O_EXCL		0x0800
#define FBSD_O_CLOEXEC		0x00100000
#define FBSD_O_DIRECTORY	0x00020000

/* The struct dirent of FreeBSD 12 and later. */
struct fbsd_dirent {
	uint64_t d_fileno;
	int64_t d_off;
	uint16_t d_reclen;
	uint8_t d_type;
	uint8_t d_pad0;
	uint16_t d_namlen;
	uint16_t d_pad1;
	char d_name[256];
};

#define FBSD_DIRENT_HDR		24	/* offsetof(struct fbsd_dirent, d_name) */

/* The FreeBSD clocks that the shim uses itself. */
#define FBSD_CLOCK_REALTIME	0
#define FBSD_CLOCK_MONOTONIC	4

/* FreeBSD signals 1 to 32 have the same numbers as MINIX signals, and the
 * same bits in a sigset_t (word 0). MINIX signal 32 (SIGPWR) carries
 * FreeBSD SIGTHR, which libthr uses to cancel and suspend threads. The
 * other FreeBSD signals are kept in the shim only.
 */
#define FBSD_SIG_LAST_SAME	32
#define FBSD_SIGTHR		32
#define SIGSET_SAME		0xffffffffU

/* FreeBSD errno values that the shim itself returns. */
#define FBSD_EPERM	1
#define FBSD_EINTR	4
#define FBSD_E2BIG	7
#define FBSD_ENOEXEC	8
#define FBSD_ENOENT	2
#define FBSD_ESRCH	3
#define FBSD_EBADF	9
#define FBSD_ENOMEM	12
#define FBSD_EFAULT	14
#define FBSD_EDEADLK	11
#define FBSD_EBUSY	16
#define FBSD_ENOTDIR	20
#define FBSD_EISDIR	21
#define FBSD_EINVAL	22
#define FBSD_ERANGE	34
#define FBSD_ELOOP	62
#define FBSD_ENAMETOOLONG	63
#define FBSD_EAGAIN	35
#define FBSD_ETIMEDOUT	60
#define FBSD_ENOSYS	78
#define FBSD_EOPNOTSUPP	45

/* entry.S */
int shim_ipc_sendrec(endpoint_t endpoint, message *msg);
struct minix_kerninfo *shim_kerninfo(void);
struct minix_park;
int shim_ipc_park(endpoint_t unpark, struct minix_park *mp);
int shim_ipc_unpark(endpoint_t lwp, const endpoint_t *lwps);
int shim_ipc_waitaddr(struct minix_waitaddr *mw);
int shim_ipc_wakeaddr(int count, vir_bytes addr);
int shim_ipc_addrkey(struct minix_addrkey *ak);

/* errno.c */
int fbsd_errno(int minix_errno);

/* lib.c */
void *memset(void *s, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
int shim_call(endpoint_t who, int type, message *m, uint64_t *result);
void shim_abort(const char *why) __dead;
void shim_log_nosys(uint64_t nr);
void shim_log_call(const struct shim_frame *f);
void shim_log_path(const char *path);	/* SHIM_TRACE only */
void shim_log_utrace(int event, uint64_t addr, const char *name); /* SHIM_TRACE only */
extern int shim_tls_set;	/* SHIM_TRACE only */
extern pid_t shim_trace_pid_cache;
pid_t shim_trace_pid(void);
void shim_log_result(const struct shim_frame *f, int r);

/* sys_signal.c */
void shim_sigtramp(uint64_t *start, uint64_t *end);

/* The handlers of the system calls (sys_*.c). */
int sys_exit(struct shim_frame *f);
int sys_getpid(struct shim_frame *f);
int sys_utrace(struct shim_frame *f);
int sys_getppid(struct shim_frame *f);
int sys_getuid(struct shim_frame *f);
int sys_geteuid(struct shim_frame *f);
int sys_shmget(struct shim_frame *f);
int sys_shmat(struct shim_frame *f);
int sys_shmdt(struct shim_frame *f);
int sys_shmctl(struct shim_frame *f);
int sys_revoke(struct shim_frame *f);
int sys_getlogin(struct shim_frame *f);
int sys_setlogin(struct shim_frame *f);
int sys_getgid(struct shim_frame *f);
int sys_getegid(struct shim_frame *f);
int sys_issetugid(struct shim_frame *f);
int sys_thr_self(struct shim_frame *f);
int sys_thr_kill(struct shim_frame *f);
int sys_kill(struct shim_frame *f);
int sys_sigprocmask(struct shim_frame *f);
int sys_sigaction(struct shim_frame *f);
void shim_fault_init(void);
int sys_clock_gettime(struct shim_frame *f);
int sys_gettimeofday(struct shim_frame *f);
int sys_getrlimit(struct shim_frame *f);
int sys_sysarch(struct shim_frame *f);
int sys_thr_new(struct shim_frame *f);
int sys_thr_exit(struct shim_frame *f);
int sys_thr_set_name(struct shim_frame *f);
int sys_umtx_op(struct shim_frame *f);
int sys_thr_suspend(struct shim_frame *f);
int sys_thr_wake(struct shim_frame *f);
int sys_rtprio_thread(struct shim_frame *f);
int sys_sigreturn(struct shim_frame *f);
int sys_sigaltstack(struct shim_frame *f);
int sys_getcontext(struct shim_frame *f);
int sys_setcontext(struct shim_frame *f);
int sys_swapcontext(struct shim_frame *f);
int sys_cpuset_getaffinity(struct shim_frame *f);
int sys_mmap(struct shim_frame *f);
int sys_munmap(struct shim_frame *f);
int sys_mprotect(struct shim_frame *f);
int sys_advice(struct shim_frame *f);
int sys_open(struct shim_frame *f);
int sys_openat(struct shim_frame *f);
int sys_close(struct shim_frame *f);
int sys_read(struct shim_frame *f);
int sys_write(struct shim_frame *f);
int sys_pread(struct shim_frame *f);
int sys_pwrite(struct shim_frame *f);
int sys_readv(struct shim_frame *f);
int sys_writev(struct shim_frame *f);
int sys_lseek(struct shim_frame *f);
int sys_fstat(struct shim_frame *f);
int sys_fstatat(struct shim_frame *f);
int sys_access(struct shim_frame *f);
int sys_faccessat(struct shim_frame *f);
int sys_readlink(struct shim_frame *f);
int sys_readlinkat(struct shim_frame *f);
int sys_ioctl(struct shim_frame *f);
int sys_fcntl(struct shim_frame *f);
int sys_dup(struct shim_frame *f);
int sys_dup2(struct shim_frame *f);
int sys_pipe2(struct shim_frame *f);
int sys_getdirentries(struct shim_frame *f);
int sys_chdir(struct shim_frame *f);
int sys_fchdir(struct shim_frame *f);
int sys_unlink(struct shim_frame *f);
int sys_unlinkat(struct shim_frame *f);
int sys_mkdir(struct shim_frame *f);
int sys_mkdirat(struct shim_frame *f);
int sys_umask(struct shim_frame *f);
int sys_pdfork(struct shim_frame *f);
int sys_pdgetpid(struct shim_frame *f);
int sys_pdkill(struct shim_frame *f);
void shim_procdesc_close(int fd);
int shim_procdesc_watch(int kq, pid_t pid);
#define FBSD_KQUEUE_CLOEXEC	0x01	/* kqueuex(2) */
int sys_posix_openpt(struct shim_frame *f);
int sys_kqueue(struct shim_frame *f);
int sys_kqueuex(struct shim_frame *f);
int sys_kevent(struct shim_frame *f);
int sys_mknodat(struct shim_frame *f);
int sys_mkfifoat(struct shim_frame *f);
int sys_mkfifo(struct shim_frame *f);
int sys_eaccess(struct shim_frame *f);
int sys_rfork(struct shim_frame *f);
int sys___getcwd(struct shim_frame *f);
int sys_kenv(struct shim_frame *f);
int sys_procctl(struct shim_frame *f);
int sys_setuid(struct shim_frame *f);
int sys_seteuid(struct shim_frame *f);
int sys_setgid(struct shim_frame *f);
int sys_setegid(struct shim_frame *f);
int sys_setresuid(struct shim_frame *f);
int sys_setresgid(struct shim_frame *f);
int sys_setgroups(struct shim_frame *f);
int sys___specialfd(struct shim_frame *f);
int sys_inotify_add_watch_at(struct shim_frame *f);
int sys_inotify_rm_watch(struct shim_frame *f);
int sys_getdtablesize(struct shim_frame *f);
int sys_getresuid(struct shim_frame *f);
int sys_getresgid(struct shim_frame *f);
int sys_pathconf(struct shim_frame *f);
int sys_fpathconf(struct shim_frame *f);
int sys___realpathat(struct shim_frame *f);
int sys_chroot(struct shim_frame *f);
int sys_funlinkat(struct shim_frame *f);
int sys_flock(struct shim_frame *f);
int sys_close_range(struct shim_frame *f);
int sys_posix_fallocate(struct shim_frame *f);
int sys_shm_open2(struct shim_frame *f);
int sys_shm_unlink(struct shim_frame *f);
int sys_pselect(struct shim_frame *f);
int sys_ppoll(struct shim_frame *f);
int sys_sigtimedwait(struct shim_frame *f);
int sys_sigwaitinfo(struct shim_frame *f);
int sys_sigwait(struct shim_frame *f);
int sys_clock_getres(struct shim_frame *f);
int sys_clock_getcpuclockid2(struct shim_frame *f);
int sys_setrlimit(struct shim_frame *f);
int sys_getrusage(struct shim_frame *f);
int sys_sigqueue(struct shim_frame *f);
int sys_msync(struct shim_frame *f);
int sys_mlockall(struct shim_frame *f);
int sys_munlockall(struct shim_frame *f);
int sys_wait6(struct shim_frame *f);
int sys_mlock(struct shim_frame *f);
struct stat;
int shim_stat(const char *path, struct stat *st);
int compat_resolve(char *buf, size_t size, int follow_last);
int compat_follow(char *buf, size_t size);
void shim_exec_path_init(void);
int sysctl_copy_out(const void *val, size_t size, void *oldp,
	size_t *oldlenp);
int sysctl_copy_out(const void *val, size_t size, void *oldp,
	size_t *oldlenp);
int shim_mib_sysctl(const int *name, unsigned int namelen, void *oldp,
    size_t *oldlenp, const void *newp, size_t newlen);
int shim_kern_proc(const int *name, unsigned int namelen, void *oldp,
    size_t *oldlenp);
void *shim_buf_get(size_t len);
void shim_buf_put(void *p, size_t len);
int shim_route_iflist(const int *name, void *oldp, size_t *oldlenp);
int sys_cap_rights_limit(struct shim_frame *f);
int vfs_fcntl(int fd, int cmd, int arg_int, vir_bytes arg_ptr,
    uint64_t *result);
int shim_fstat(int fd, struct stat *st);
int sys_socket(struct shim_frame *f);
int sys_socketpair(struct shim_frame *f);
int sys_bind(struct shim_frame *f);
int sys_connect(struct shim_frame *f);
int sys_listen(struct shim_frame *f);
int sys_accept(struct shim_frame *f);
int sys_accept4(struct shim_frame *f);
int sys_getsockname(struct shim_frame *f);
int sys_getpeername(struct shim_frame *f);
int sys_setsockopt(struct shim_frame *f);
int sys_getsockopt(struct shim_frame *f);
int sys_sendto(struct shim_frame *f);
int sys_recvfrom(struct shim_frame *f);
int sys_sendmsg(struct shim_frame *f);
int sys_recvmsg(struct shim_frame *f);
int sys_shutdown(struct shim_frame *f);
int sys_statfs(struct shim_frame *f);
int sys_fstatfs(struct shim_frame *f);
int sys_getfsstat(struct shim_frame *f);
int sys_sendfile(struct shim_frame *f);
int sys_copy_file_range(struct shim_frame *f);
int sys_link(struct shim_frame *f);
int sys_linkat(struct shim_frame *f);
int sys_symlink(struct shim_frame *f);
int sys_symlinkat(struct shim_frame *f);
int sys_rename(struct shim_frame *f);
int sys_renameat(struct shim_frame *f);
int sys_rmdir(struct shim_frame *f);
int sys_chmod(struct shim_frame *f);
int sys_fchmodat(struct shim_frame *f);
int sys_fchmod(struct shim_frame *f);
int sys_chown(struct shim_frame *f);
int sys_lchown(struct shim_frame *f);
int sys_fchownat(struct shim_frame *f);
int sys_fchown(struct shim_frame *f);
int sys_truncate(struct shim_frame *f);
int sys_ftruncate(struct shim_frame *f);
int sys_fsync(struct shim_frame *f);
int sys_sync(struct shim_frame *f);
int sys_futimens(struct shim_frame *f);
int sys_utimensat(struct shim_frame *f);
int sys_utimes(struct shim_frame *f);
int sys_lutimes(struct shim_frame *f);
int sys_futimes(struct shim_frame *f);
int sys_sysctl(struct shim_frame *f);
int sys_sysctlbyname(struct shim_frame *f);
int sys_getrandom(struct shim_frame *f);
int sys_fork(struct shim_frame *f);
int sys_execve(struct shim_frame *f);
int sys_wait4(struct shim_frame *f);
int sys_setsid(struct shim_frame *f);
int sys_setpgid(struct shim_frame *f);
int sys_getpgrp(struct shim_frame *f);
int sys_getgroups(struct shim_frame *f);
int sys_select(struct shim_frame *f);
int sys_poll(struct shim_frame *f);
int sys_nanosleep(struct shim_frame *f);
int sys_clock_nanosleep(struct shim_frame *f);
int sys_sigsuspend(struct shim_frame *f);
int sys_sigpending(struct shim_frame *f);
int sys_setitimer(struct shim_frame *f);
int sys_getitimer(struct shim_frame *f);
int sys_getpgid(struct shim_frame *f);
int sys_getpriority(struct shim_frame *f);
int sys_setpriority(struct shim_frame *f);
int sys_getsid(struct shim_frame *f);
int sys_sched_yield(struct shim_frame *f);
int sys_sched_get_priority_max(struct shim_frame *f);
int sys_sched_get_priority_min(struct shim_frame *f);
int sys_sched_getscheduler(struct shim_frame *f);
int sys_sched_getparam(struct shim_frame *f);
int sys_sched_setscheduler(struct shim_frame *f);
int sys_sched_setparam(struct shim_frame *f);
int sys_sched_rr_get_interval(struct shim_frame *f);

#endif /* !FBSDSHIM_H */
