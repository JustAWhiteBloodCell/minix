#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <sys/lwp.h>

#include <errno.h>
#include <lwp.h>
#include <string.h>
#include <ucontext.h>

/*
 * Make a thread in the calling process. The thread starts with the
 * instruction pointer, the stack pointer and the TLS base in 'ucp'; make the
 * context with _lwp_makecontext(). On success, '*new_lwp' is the ID of the
 * thread.
 */
int
_lwp_create(const ucontext_t *ucp, unsigned long flags, lwpid_t *new_lwp)
{
	message m;
	int r;

	if (flags & LWP_SUSPENDED) {
		errno = EINVAL;
		return -1;
	}

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_thread.entry = (vir_bytes)_UC_MACHINE_PC(ucp);
#ifdef __x86_64__
	/*
	 * The thread starts with the exact %rsp of the context: its return
	 * address is there. (_UC_MACHINE_SP is below the red zone.) The start
	 * function takes its argument in %rdi.
	 */
	m.m_lc_pm_thread.stack = (vir_bytes)ucp->uc_mcontext.__gregs[_REG_RSP];
	m.m_lc_pm_thread.arg = (vir_bytes)ucp->uc_mcontext.__gregs[_REG_RDI];
#else
	m.m_lc_pm_thread.stack = (vir_bytes)_UC_MACHINE_SP(ucp);
#endif
	if (ucp->uc_flags & _UC_TLSBASE)
		m.m_lc_pm_thread.tls = (vir_bytes)ucp->uc_mcontext._mc_tlsbase;
	/*
	 * PM writes the ID before the thread runs: on SMP the thread can run
	 * on another CPU before this call returns, and other threads read
	 * the ID, for example to unpark the thread.
	 */
	m.m_lc_pm_thread.lid = (vir_bytes)new_lwp;

	if ((r = _syscall(PM_PROC_NR, PM_THREAD_CREATE, &m)) < 0)
		return -1;

	if (new_lwp != NULL)
		*new_lwp = (lwpid_t)r;
	return 0;
}

/*
 * End the calling thread. When the last thread ends, the process exits with
 * status 0.
 */
int
_lwp_exit(void)
{
	message m;

	memset(&m, 0, sizeof(m));
	(void)_syscall(PM_PROC_NR, PM_THREAD_EXIT, &m);

	/* Not reached. */
	return -1;
}
