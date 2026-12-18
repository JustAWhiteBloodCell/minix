#include "syslib.h"

#include <string.h>

int
srv_kill(pid_t pid, int sig)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_rs_pm_srv_kill.pid = pid;
	m.m_rs_pm_srv_kill.nr = sig;
	m.m_rs_pm_srv_kill.session = NONE;
	return _taskcall(PM_PROC_NR, PM_SRV_KILL, &m);
}

/*
 * Send a signal of a terminal to process group 'pgrp' in the session of
 * process 'session', for example the controlling process of the terminal.
 * With signal 0, only check that the group is in that session. PM gives
 * EPERM for a group in an other session, and ESRCH for a group that has no
 * processes.
 */
int
srv_kill_session(endpoint_t session, pid_t pgrp, int sig)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_rs_pm_srv_kill.pid = -pgrp;
	m.m_rs_pm_srv_kill.nr = sig;
	m.m_rs_pm_srv_kill.session = session;
	return _taskcall(PM_PROC_NR, PM_SRV_KILL, &m);
}

/*
 * Tell PM that process group 'pgrp' is the foreground process group of the
 * controlling terminal of the session of process 'session' (tcsetpgrp(3)).
 * PM checks the group as srv_kill_session() with signal 0 does, and keeps
 * it for the process information of MIB (p_tpgid). With 'pgrp' 0, the
 * terminal has no foreground group.
 */
int
srv_set_foreground(endpoint_t session, pid_t pgrp)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_rs_pm_srv_kill.pid = -pgrp;
	m.m_rs_pm_srv_kill.nr = 0;
	m.m_rs_pm_srv_kill.session = session;
	m.m_rs_pm_srv_kill.foreground = 1;
	return _taskcall(PM_PROC_NR, PM_SRV_KILL, &m);
}

/*
 * Job control of a terminal driver. May process 'proc' read (signal
 * SIGTTIN) or write (signal SIGTTOU) a terminal that has foreground process
 * group 'fgpgrp' and that is the controlling terminal of the session of
 * process 'session'? PM gives:
 *	OK	yes: the process is in the foreground group, or not in the
 *		session, or the terminal has no foreground group;
 *	EAGAIN	no: PM sent the signal, and it stopped the process group.
 *		The driver keeps the request until the group is in the
 *		foreground. With signal 0, PM only gives EAGAIN;
 *	EINTR	no: PM sent the signal, and the process catches it;
 *	EIO	no: the process ignores or blocks SIGTTIN, or its group is
 *		orphaned. For SIGTTOU, a process that ignores or blocks the
 *		signal gets OK.
 */
int
srv_job_access(endpoint_t proc, endpoint_t session, pid_t fgpgrp, int sig)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_pm_job_access.proc = proc;
	m.m_lsys_pm_job_access.session = session;
	m.m_lsys_pm_job_access.fgpgrp = fgpgrp;
	m.m_lsys_pm_job_access.sig = sig;
	return _taskcall(PM_PROC_NR, PM_JOB_ACCESS, &m);
}
