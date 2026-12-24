/*
 * Calls that wait of the FreeBSD shim: select, poll, nanosleep,
 * sigsuspend, and the interval timers.
 */
#include "shim.h"

#include <sys/select.h>
#include <sys/time.h>
#include <signal.h>
#include <minix/callnr.h>
#include <minix/com.h>

#define SIGSET_SAME	0x7fffffffU

/* The struct timeval of FreeBSD and of MINIX have the same layout on
 * amd64: a 64-bit time_t, and the microseconds in the next 8 bytes (a long
 * on FreeBSD, an int and padding on MINIX). The shim copies it.
 */
static void
timeval_in(const int64_t *ftv, struct timeval *tv)
{
	tv->tv_sec = ftv[0];
	tv->tv_usec = (suseconds_t) ftv[1];
}

static int
vfs_select(int nfds, void *rd, void *wr, void *ex, struct timeval *tv,
	uint64_t *result)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_select.nfds = nfds;
	m.m_lc_vfs_select.readfds = rd;
	m.m_lc_vfs_select.writefds = wr;
	m.m_lc_vfs_select.errorfds = ex;
	m.m_lc_vfs_select.timeout = (vir_bytes) tv;
	return shim_call(VFS_PROC_NR, VFS_SELECT, &m, result);
}

/* select(int nd, fd_set *in, fd_set *ou, fd_set *ex, struct timeval *tv).
 * A fd_set of FreeBSD is an array of 64-bit words and one of MINIX an
 * array of 32-bit words: on a little-endian machine the bits are at the
 * same places. MINIX has FD_SETSIZE descriptors.
 */
int
sys_select(struct shim_frame *f)
{
	struct timeval tv;

	if ((int) f->rdi < 0 || (int) f->rdi > FD_SETSIZE)
		return FBSD_EINVAL;
	if (f->r8 != 0)
		timeval_in((const int64_t *) f->r8, &tv);
	return vfs_select((int) f->rdi, (void *) f->rsi, (void *) f->rdx,
	    (void *) f->r10, f->r8 != 0 ? &tv : NULL, &f->result);
}

/* struct pollfd has the same layout on FreeBSD and MINIX. */
struct fbsd_pollfd {
	int32_t fd;
	int16_t events;
	int16_t revents;
};

#define FBSD_POLLIN	0x0001
#define FBSD_POLLPRI	0x0002
#define FBSD_POLLOUT	0x0004
#define FBSD_POLLRDNORM	0x0040
#define FBSD_POLLWRNORM	FBSD_POLLOUT
#define FBSD_POLLRDBAND	0x0080
#define FBSD_POLLWRBAND	0x0100
#define FBSD_POLLNVAL	0x0020

#define POLL_READ	(FBSD_POLLIN | FBSD_POLLRDNORM)
#define POLL_WRITE	(FBSD_POLLOUT | FBSD_POLLWRNORM)
#define POLL_EXCEPT	(FBSD_POLLPRI | FBSD_POLLRDBAND | FBSD_POLLWRBAND)

/* poll(struct pollfd *fds, u_int nfds, int timeout), with select. */
int
sys_poll(struct shim_frame *f)
{
	struct fbsd_pollfd *fds = (struct fbsd_pollfd *) f->rdi;
	unsigned int n = (unsigned int) f->rsi, i;
	int timeout = (int) f->rdx, nfds = 0, r;
	fd_set rd, wr, ex;
	struct timeval tv;
	uint64_t count = 0, res;

	FD_ZERO(&rd);
	FD_ZERO(&wr);
	FD_ZERO(&ex);
	for (i = 0; i < n; i++) {
		fds[i].revents = 0;
		if (fds[i].fd < 0)
			continue;
		if (fds[i].fd >= FD_SETSIZE)
			return FBSD_EINVAL;
		if (fds[i].events & POLL_READ)
			FD_SET(fds[i].fd, &rd);
		if (fds[i].events & POLL_WRITE)
			FD_SET(fds[i].fd, &wr);
		FD_SET(fds[i].fd, &ex);
		if (fds[i].fd >= nfds)
			nfds = fds[i].fd + 1;
	}
	if (timeout >= 0) {
		tv.tv_sec = timeout / 1000;
		tv.tv_usec = (timeout % 1000) * 1000;
	}
	r = vfs_select(nfds, &rd, &wr, &ex, timeout >= 0 ? &tv : NULL, &res);
	if (r == FBSD_EBADF) {
		/* Find the bad descriptors one by one. */
		for (i = 0; i < n; i++) {
			if (fds[i].fd < 0)
				continue;
			FD_ZERO(&rd);
			FD_SET(fds[i].fd, &rd);
			tv.tv_sec = tv.tv_usec = 0;
			if (vfs_select(fds[i].fd + 1, &rd, NULL, NULL, &tv,
			    &res) == FBSD_EBADF) {
				fds[i].revents = FBSD_POLLNVAL;
				count++;
			}
		}
		f->result = count;
		return 0;
	}
	if (r != 0)
		return r;
	for (i = 0; i < n; i++) {
		if (fds[i].fd < 0)
			continue;
		if (FD_ISSET(fds[i].fd, &rd))
			fds[i].revents |= fds[i].events & POLL_READ;
		if (FD_ISSET(fds[i].fd, &wr))
			fds[i].revents |= fds[i].events & POLL_WRITE;
		if (FD_ISSET(fds[i].fd, &ex))
			fds[i].revents |= fds[i].events & POLL_EXCEPT;
		if (fds[i].revents != 0)
			count++;
	}
	f->result = count;
	return 0;
}

/* nanosleep(const struct timespec *rqtp, struct timespec *rmtp), with
 * select, as in the MINIX libc. The remaining time is 0.
 */
int
sys_nanosleep(struct shim_frame *f)
{
	const int64_t *ts = (const int64_t *) f->rdi;
	struct timeval tv;
	uint64_t res;
	int r;

	if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000)
		return FBSD_EINVAL;
	tv.tv_sec = ts[0];
	tv.tv_usec = (suseconds_t) ((ts[1] + 999) / 1000);
	r = vfs_select(0, NULL, NULL, NULL, &tv, &res);
	if (f->rsi != 0)
		memset((void *) f->rsi, 0, 2 * sizeof(int64_t));
	f->result = 0;
	return r;
}

/* clock_nanosleep(clockid_t, int flags, const struct timespec *,
 * struct timespec *): only relative sleeps.
 */
int
sys_clock_nanosleep(struct shim_frame *f)
{
	struct shim_frame nf = *f;
	int r;

	if (f->rsi != 0)		/* TIMER_ABSTIME */
		return FBSD_EINVAL;
	nf.rdi = f->rdx;
	nf.rsi = f->r10;
	r = sys_nanosleep(&nf);
	f->result = 0;
	return r;	/* clock_nanosleep returns the error, not -1 */
}

/* sigsuspend(const sigset_t *sigmask) */
int
sys_sigsuspend(struct shim_frame *f)
{
	const uint32_t *set = (const uint32_t *) f->rdi;
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_sigset.set.__bits[0] = set[0] & SIGSET_SAME;
	return shim_call(PM_PROC_NR, PM_SIGSUSPEND, &m, &f->result);
}

/* sigpending(sigset_t *set) */
int
sys_sigpending(struct shim_frame *f)
{
	uint32_t *set = (uint32_t *) f->rdi;
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	if ((r = shim_call(PM_PROC_NR, PM_SIGPENDING, &m, &f->result)) != 0)
		return r;
	memset(set, 0, 4 * sizeof(uint32_t));
	set[0] = m.m_pm_lc_sigset.set.__bits[0] & SIGSET_SAME;
	f->result = 0;
	return 0;
}

/* setitimer(int which, const struct itimerval *value,
 * struct itimerval *ovalue): struct itimerval is two struct timeval, with
 * the same layout. The numbers of the timers are the same.
 */
int
sys_setitimer(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_itimer.which = (int) f->rdi;
	m.m_lc_pm_itimer.value = (vir_bytes) f->rsi;
	m.m_lc_pm_itimer.ovalue = (vir_bytes) f->rdx;
	return shim_call(PM_PROC_NR, PM_ITIMER, &m, &f->result);
}

/* getitimer(int which, struct itimerval *value) */
int
sys_getitimer(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_itimer.which = (int) f->rdi;
	m.m_lc_pm_itimer.ovalue = (vir_bytes) f->rsi;
	return shim_call(PM_PROC_NR, PM_ITIMER, &m, &f->result);
}

/* getpgid(pid_t pid) */
int
sys_getpgid(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_getsid.pid = (pid_t) f->rdi;
	return shim_call(PM_PROC_NR, PM_GETPGID, &m, &f->result);
}

/* getsid(pid_t pid) */
int
sys_getsid(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_getsid.pid = (pid_t) f->rdi;
	return shim_call(PM_PROC_NR, PM_GETSID, &m, &f->result);
}

/* sched_yield(void): a sleep of 0 seconds lets other processes run. */
int
sys_sched_yield(struct shim_frame *f)
{
	struct timeval tv = { 0, 0 };
	uint64_t res;

	f->result = 0;
	(void) vfs_select(0, NULL, NULL, NULL, &tv, &res);
	return 0;
}
