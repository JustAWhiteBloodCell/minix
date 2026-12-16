#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <unistd.h>
#include <string.h>

/*
 * getpgid(2). On MINIX a process group is the session of the process:
 * setpgid(2) can only make a new session. Thus PM gives the process group
 * with the getsid(2) call.
 */
pid_t getpgid(pid_t p)
{
  message m;

  memset(&m, 0, sizeof(m));
  m.m_lc_pm_getsid.pid = p;
  return(_syscall(PM_PROC_NR, PM_GETSID, &m));
}
