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

#include <minix/callnr.h>
#include <minix/com.h>

#define FBSD_SYS_syscall	0
#define FBSD_SYS_exit		1
#define FBSD_SYS_read		3
#define FBSD_SYS_write		4
#define FBSD_SYS_getpid		20
#define FBSD_SYS___syscall	198
#define FBSD_SYS_MAXSYSCALL	600

static int
sys_exit(struct shim_frame *f)
{
	message m;
	uint64_t res;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_exit.status = (int) f->rdi;
	(void) shim_call(PM_PROC_NR, PM_EXIT, &m, &res);
	shim_abort("exit returned\n");
}

static int
rw(struct shim_frame *f, int type)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readwrite.fd = (int) f->rdi;
	m.m_lc_vfs_readwrite.buf = (vir_bytes) f->rsi;
	m.m_lc_vfs_readwrite.len = (size_t) f->rdx;
	return shim_call(VFS_PROC_NR, type, &m, &f->result);
}

static int
sys_read(struct shim_frame *f)
{
	return rw(f, VFS_READ);
}

static int
sys_write(struct shim_frame *f)
{
	return rw(f, VFS_WRITE);
}

static int
sys_getpid(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	return shim_call(PM_PROC_NR, PM_GETPID, &m, &f->result);
}

static const shim_handler_t table[FBSD_SYS_MAXSYSCALL] = {
	[FBSD_SYS_exit]		= sys_exit,
	[FBSD_SYS_read]		= sys_read,
	[FBSD_SYS_write]	= sys_write,
	[FBSD_SYS_getpid]	= sys_getpid,
};

static int
dispatch(struct shim_frame *f)
{
	if (f->nr >= FBSD_SYS_MAXSYSCALL || table[f->nr] == NULL)
		return FBSD_ENOSYS;
	return table[f->nr](f);
}

int shim_syscall(struct shim_frame *f);

/* Run the FreeBSD system call in 'f'. Return 0, or a FreeBSD errno value,
 * which entry.S returns in %rax with the carry flag set.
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
	f->result = ind.result;
	f->result2 = ind.result2;
	return r;
}

int
shim_syscall(struct shim_frame *f)
{
	int r;

	f->result = 0;
	f->result2 = f->rdx;
	if ((r = syscall_frame(f)) != 0)
		f->result = r;
	else
		f->rdx = f->result2;
	return r;
}
