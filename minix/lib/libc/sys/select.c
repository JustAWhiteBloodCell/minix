#include <sys/cdefs.h>
#include <lib.h>
#include "namespace.h"

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/time.h>
#include <sys/select.h>

int _sys___sigprocmask14(int, const sigset_t *, sigset_t *);
int _sys___select50(int, fd_set *, fd_set *, fd_set *, struct timeval *);
int _sys___pselect50(int, fd_set *, fd_set *, fd_set *,
	const struct timespec *, const sigset_t *);
int __minix_pselect(int, fd_set *, fd_set *, fd_set *,
	const struct timeval *, const sigset_t *);
int __minix_pollselect(int, fd_set *, fd_set *, fd_set *, fd_set *,
	const struct timeval *, const sigset_t *);

#ifdef __weak_alias
__weak_alias(__select50, _sys___select50)
__weak_alias(select, _sys___select50)
__weak_alias(__pselect50, _sys___pselect50)
#endif

int _sys___select50(int nfds,
	fd_set *readfds, fd_set *writefds, fd_set *errorfds,
	struct timeval *timeout)
{
  message m;

  memset(&m, 0, sizeof(m));
  m.m_lc_vfs_select.nfds = nfds;
  m.m_lc_vfs_select.readfds = readfds;
  m.m_lc_vfs_select.writefds = writefds;
  m.m_lc_vfs_select.errorfds = errorfds;
  m.m_lc_vfs_select.timeout = (vir_bytes)timeout;

  return (_syscall(VFS_PROC_NR, VFS_SELECT, &m));
}

/*
 * select(2) with the signal mask 'mask' while the call waits, if 'mask' is
 * not NULL. PM sets the mask and gives the count of caught signals of the
 * thread. VFS returns EINTR at once if a caught signal came after that, so
 * a signal that the mask lets through cannot come in the gap before the
 * select waits.
 */
int
__minix_pselect(int nfds, fd_set *readfds, fd_set *writefds,
	fd_set *errorfds, const struct timeval *timeout, const sigset_t *mask)
{
  return __minix_pollselect(nfds, readfds, writefds, errorfds, NULL,
	timeout, mask);
}

/*
 * __minix_pselect() for poll(2): if 'hupfds' is not NULL, VFS also watches
 * its descriptors for a hang-up (POLLHUP), and on return 'hupfds' has the
 * descriptors that have one.
 */
int
__minix_pollselect(int nfds, fd_set *readfds, fd_set *writefds,
	fd_set *errorfds, fd_set *hupfds, const struct timeval *timeout,
	const sigset_t *mask)
{
  message m;
  sigset_t oldmask;
  unsigned int sigcount;
  int r, saved_errno;

  if (mask == NULL && hupfds == NULL)
	return _sys___select50(nfds, readfds, writefds, errorfds,
	    (struct timeval *)timeout);

  if (mask == NULL) {
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_select.nfds = nfds;
	m.m_lc_vfs_select.readfds = readfds;
	m.m_lc_vfs_select.writefds = writefds;
	m.m_lc_vfs_select.errorfds = errorfds;
	m.m_lc_vfs_select.timeout = (vir_bytes)timeout;
	m.m_lc_vfs_select.flags = VFS_SELECT_HUP;
	m.m_lc_vfs_select.hupfds = hupfds;
	return (_syscall(VFS_PROC_NR, VFS_SELECT, &m));
  }

  memset(&m, 0, sizeof(m));
  m.m_lc_pm_sigset.how = SIG_SETMASK;
  m.m_lc_pm_sigset.set = *mask;
  if (_syscall(PM_PROC_NR, PM_SIGPROCMASK, &m) < 0)
	return -1;
  oldmask = m.m_pm_lc_sigset.set;
  sigcount = m.m_pm_lc_sigset.sigcount;

  memset(&m, 0, sizeof(m));
  m.m_lc_vfs_select.nfds = nfds;
  m.m_lc_vfs_select.readfds = readfds;
  m.m_lc_vfs_select.writefds = writefds;
  m.m_lc_vfs_select.errorfds = errorfds;
  m.m_lc_vfs_select.timeout = (vir_bytes)timeout;
  m.m_lc_vfs_select.flags = VFS_SELECT_SIGCOUNT;
  m.m_lc_vfs_select.sigcount = sigcount;
  if (hupfds != NULL) {
	m.m_lc_vfs_select.flags |= VFS_SELECT_HUP;
	m.m_lc_vfs_select.hupfds = hupfds;
  }
  r = _syscall(VFS_PROC_NR, VFS_SELECT, &m);

  saved_errno = errno;
  _sys___sigprocmask14(SIG_SETMASK, &oldmask, NULL);
  errno = saved_errno;
  return r;
}

int
_sys___pselect50(int nfds, fd_set *readfds, fd_set *writefds,
	fd_set *errorfds, const struct timespec *timeout, const sigset_t *mask)
{
  struct timeval tv;

  if (timeout != NULL) {
	if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 ||
	    timeout->tv_nsec >= 1000000000L) {
		errno = EINVAL;
		return -1;
	}
	/* Round up: the call must not return before the time-out. */
	tv.tv_sec = timeout->tv_sec;
	tv.tv_usec = (timeout->tv_nsec + 999) / 1000;
	if (tv.tv_usec == 1000000) {
		tv.tv_sec++;
		tv.tv_usec = 0;
	}
  }
  return __minix_pselect(nfds, readfds, writefds, errorfds,
	timeout != NULL ? &tv : NULL, mask);
}
