#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <errno.h>
#include <signal.h>
#include <string.h>

/*
 * The sigqueueinfo system call. Send signal info->si_signo with the value
 * info->si_value to process 'pid'. PM sets the code (SI_QUEUE), the sender
 * and the user ID itself: it does not use these fields of 'info'.
 * sigqueue(2) in lib/libc/sys calls this function.
 */
int
sigqueueinfo(pid_t pid, const siginfo_t *info)
{
	message m;

	if (info == NULL) {
		errno = EFAULT;
		return -1;
	}
	memset(&m, 0, sizeof(m));
	m.m_lc_pm_sigqueue.pid = pid;
	m.m_lc_pm_sigqueue.nr = info->si_signo;
	m.m_lc_pm_sigqueue.value = (intptr_t) info->si_value.sival_ptr;
	return _syscall(PM_PROC_NR, PM_SIGQUEUE, &m);
}
