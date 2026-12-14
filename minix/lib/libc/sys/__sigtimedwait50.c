#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <signal.h>
#include <string.h>
#include <time.h>

/*
 * The sigtimedwait system call. Wait until a signal in 'set' is pending, and
 * accept it. PM gives the signal number only: 'info' gets the number and
 * the code SI_NOINFO. sigtimedwait(2), sigwaitinfo(2) and sigwait(3) in
 * lib/libc/sys call this function.
 */
int
____sigtimedwait50(const sigset_t * __restrict set,
	siginfo_t * __restrict info, const struct timespec * __restrict timeout)
{
	message m;
	int signo;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_sigwait.set = *set;
	if (timeout != NULL) {
		m.m_lc_pm_sigwait.flags = PM_SIGWAIT_TIMEOUT;
		m.m_lc_pm_sigwait.sec = timeout->tv_sec;
		m.m_lc_pm_sigwait.nsec = timeout->tv_nsec;
	}

	if ((signo = _syscall(PM_PROC_NR, PM_SIGTIMEDWAIT, &m)) < 0)
		return -1;

	if (info != NULL) {
		memset(info, 0, sizeof(*info));
		info->si_signo = signo;
		info->si_code = SI_NOINFO;
	}
	return signo;
}
