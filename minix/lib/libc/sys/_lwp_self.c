#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <sys/lwp.h>
#include <sys/lwpctl.h>

#include <errno.h>
#include <lwp.h>
#include <string.h>

/* The ID of a thread is the endpoint of its process slot. */
lwpid_t
_lwp_self(void)
{
	message m;

	memset(&m, 0, sizeof(m));
	return (lwpid_t)_syscall(PM_PROC_NR, PM_THREAD_SELF, &m);
}

/* Send signal 'sig' to thread 'lwp' of the calling process. */
int
_lwp_kill(lwpid_t lwp, int sig)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_lwp.lwp = lwp;
	m.m_lc_pm_lwp.sig = sig;
	return _syscall(PM_PROC_NR, PM_THREAD_KILL, &m) < 0 ? -1 : 0;
}

int
_lwp_setname(lwpid_t lwp, const char *name)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_lwp.lwp = lwp;
	m.m_lc_pm_lwp.addr = (vir_bytes)name;
	m.m_lc_pm_lwp.count = strlen(name);
	m.m_lc_pm_lwp.flags = PM_NAME_SET;
	return _syscall(PM_PROC_NR, PM_THREAD_NAME, &m) < 0 ? -1 : 0;
}

int
_lwp_getname(lwpid_t lwp, char *name, size_t len)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_lwp.lwp = lwp;
	m.m_lc_pm_lwp.addr = (vir_bytes)name;
	m.m_lc_pm_lwp.count = len;
	return _syscall(PM_PROC_NR, PM_THREAD_NAME, &m) < 0 ? -1 : 0;
}

/*
 * The kernel does not tell the CPU of a thread. LWPCTL_CPU_NONE makes
 * libpthread block a thread that waits for a lock at once, and not spin
 * while the owner of the lock runs: on one CPU, the owner cannot run while
 * the waiter spins.
 */
static lwpctl_t lwpctl_none = { .lc_curcpu = LWPCTL_CPU_NONE };

int
_lwp_ctl(int features, struct lwpctl **address)
{

	*address = &lwpctl_none;
	return 0;
}

/* The kernel cannot stop one thread on request yet. */
int
_lwp_suspend(lwpid_t lwp)
{

	errno = ENOTSUP;
	return -1;
}

int
_lwp_continue(lwpid_t lwp)
{

	errno = ENOTSUP;
	return -1;
}
