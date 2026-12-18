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
