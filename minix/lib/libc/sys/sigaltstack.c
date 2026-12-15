#include <sys/cdefs.h>
#include <lib.h>
#include "namespace.h"

#include <string.h>
#include <signal.h>

/* sigaltstack(2): get and set the alternate signal stack of the calling
 * thread. PM keeps the stack. PM must know the stack pointer of the caller
 * to tell if the caller runs on the alternate stack. <signal.h> gives the
 * function the symbol name __sigaltstack14.
 */
int sigaltstack(const stack_t * __restrict ss, stack_t * __restrict oss)
{
	message m;
	volatile char here;

	memset(&m, 0, sizeof(m));
	if (ss != NULL) {
		m.m_lc_pm_sigaltstack.set = 1;
		m.m_lc_pm_sigaltstack.sp = (vir_bytes) ss->ss_sp;
		m.m_lc_pm_sigaltstack.size = ss->ss_size;
		m.m_lc_pm_sigaltstack.flags = ss->ss_flags;
	}
	m.m_lc_pm_sigaltstack.cursp = (vir_bytes) &here;

	if (_syscall(PM_PROC_NR, PM_SIGALTSTACK, &m) < 0)
		return -1;

	if (oss != NULL) {
		oss->ss_sp = (void *) m.m_lc_pm_sigaltstack.sp;
		oss->ss_size = m.m_lc_pm_sigaltstack.size;
		oss->ss_flags = m.m_lc_pm_sigaltstack.flags;
	}
	return 0;
}
