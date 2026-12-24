#include <sys/cdefs.h>
#include <lib.h>
#include "namespace.h"

#ifdef __weak_alias
__weak_alias(syscall, _syscall)
#endif

int _syscall(endpoint_t who, int syscallnr, message *msgptr)
{
  message request;
  int status;

  msgptr->m_type = syscallnr;
  request = *msgptr;
  /* A signal handler with SA_RESTART interrupted the call, and the call did no
   * work: the reply is ESIGRESTART, after the handler. Send the call again. A
   * reply has the negative error code; libc is not _SYSTEM code, thus its
   * error codes are positive.
   */
  while ((status = ipc_sendrec(who, msgptr)) == 0 &&
      msgptr->m_type == -ESIGRESTART)
	*msgptr = request;
  if (status != 0) {
	/* 'ipc_sendrec' itself failed. */
	/* XXX - strerror doesn't know all the codes */
	msgptr->m_type = status;
  }
  if (msgptr->m_type < 0) {
	errno = -msgptr->m_type;
	return(-1);
  }
  return(msgptr->m_type);
}
