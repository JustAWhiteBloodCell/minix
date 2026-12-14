#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <string.h>
#include <unistd.h>

/* The fork system call. fork() in gen/pthread_atfork.c calls it, and runs
 * the pthread_atfork(3) handlers around it.
 */
pid_t __fork(void);

#if defined(_LIBMINC) && defined(__weak_alias)
/* System services have no pthread_atfork(3) handlers. */
__weak_alias(fork, __fork)
#endif

pid_t
__fork(void)
{
  message m;

  memset(&m, 0, sizeof(m));
  return(_syscall(PM_PROC_NR, PM_FORK, &m));
}
