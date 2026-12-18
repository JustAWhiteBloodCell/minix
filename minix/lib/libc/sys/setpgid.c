#include <sys/cdefs.h>
#include <lib.h>
#include "namespace.h"

#include <string.h>
#include <unistd.h>

int setpgid(pid_t pid, pid_t pgid)
{
  message m;

  memset(&m, 0, sizeof(m));
  m.m_lc_pm_setpgid.pid = pid;
  m.m_lc_pm_setpgid.pgid = pgid;
  return(_syscall(PM_PROC_NR, PM_SETPGID, &m));
}
