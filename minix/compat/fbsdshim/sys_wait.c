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

/* select in VFS. With 'mask', the signal mask is *mask while the call
 * waits, as in pselect(2) of the MINIX libc: PM sets the mask and gives
 * the count of caught signals, and VFS returns EINTR at once if a caught
 * signal came after that. Thus a signal that the mask lets through cannot
 * come in the gap before the select waits.
 */
static int
vfs_select(int nfds, void *rd, void *wr, void *ex, void *hup,
	struct timeval *tv, const uint32_t *mask, uint64_t *result)
{
	message m;
	sigset_t old;
	uint64_t res;
	unsigned int sigcount = 0;
	int r;

	if (mask != NULL) {
		memset(&m, 0, sizeof(m));
		m.m_lc_pm_sigset.how = SIG_SETMASK;
		m.m_lc_pm_sigset.set.__bits[0] = mask[0] & SIGSET_SAME;
		if ((r = shim_call(PM_PROC_NR, PM_SIGPROCMASK, &m, &res)) != 0)
			return r;
		old = m.m_pm_lc_sigset.set;
		sigcount = m.m_pm_lc_sigset.sigcount;
	}
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_select.nfds = nfds;
	m.m_lc_vfs_select.readfds = rd;
	m.m_lc_vfs_select.writefds = wr;
	m.m_lc_vfs_select.errorfds = ex;
	m.m_lc_vfs_select.timeout = (vir_bytes) tv;
	if (mask != NULL) {
		m.m_lc_vfs_select.flags = VFS_SELECT_SIGCOUNT;
		m.m_lc_vfs_select.sigcount = sigcount;
	}
	if (hup != NULL) {
		m.m_lc_vfs_select.flags |= VFS_SELECT_HUP;
		m.m_lc_vfs_select.hupfds = hup;
	}
	r = shim_call(VFS_PROC_NR, VFS_SELECT, &m, result);
	if (mask != NULL) {
		memset(&m, 0, sizeof(m));
		m.m_lc_pm_sigset.how = SIG_SETMASK;
		m.m_lc_pm_sigset.set = old;
		(void) shim_call(PM_PROC_NR, PM_SIGPROCMASK, &m, &res);
	}
	return r;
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
	    (void *) f->r10, NULL, f->r8 != 0 ? &tv : NULL, NULL, &f->result);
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
#define FBSD_POLLHUP	0x0010
#define FBSD_POLLNVAL	0x0020

#define POLL_READ	(FBSD_POLLIN | FBSD_POLLRDNORM)
#define POLL_WRITE	(FBSD_POLLOUT | FBSD_POLLWRNORM)
#define POLL_EXCEPT	(FBSD_POLLPRI | FBSD_POLLRDBAND | FBSD_POLLWRBAND)

/* poll with select. 'tv' is the time-out, or NULL; 'mask' as in
 * vfs_select().
 */
static int
poll_select(struct fbsd_pollfd *fds, unsigned int n, struct timeval *tvp,
	const uint32_t *mask, uint64_t *result)
{
	unsigned int i;
	int nfds = 0, r;
	fd_set rd, wr, ex, hup;
	struct timeval tv;
	uint64_t count = 0, res;

	FD_ZERO(&rd);
	FD_ZERO(&wr);
	FD_ZERO(&ex);
	FD_ZERO(&hup);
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
		FD_SET(fds[i].fd, &hup);
		if (fds[i].fd >= nfds)
			nfds = fds[i].fd + 1;
	}
	r = vfs_select(nfds, &rd, &wr, &ex, &hup, tvp, mask, &res);
	if (r == FBSD_EBADF) {
		/* Find the bad descriptors one by one. */
		for (i = 0; i < n; i++) {
			if (fds[i].fd < 0)
				continue;
			FD_ZERO(&rd);
			FD_SET(fds[i].fd, &rd);
			tv.tv_sec = tv.tv_usec = 0;
			if (vfs_select(fds[i].fd + 1, &rd, NULL, NULL, NULL,
			    &tv, NULL, &res) == FBSD_EBADF) {
				fds[i].revents = FBSD_POLLNVAL;
				count++;
			}
		}
		*result = count;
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
		/* POLLHUP and POLLOUT do not come together (POSIX). */
		if (FD_ISSET(fds[i].fd, &hup))
			fds[i].revents = (fds[i].revents & ~POLL_WRITE) |
			    FBSD_POLLHUP;
		if (fds[i].revents != 0)
			count++;
	}
	*result = count;
	return 0;
}

/* poll(struct pollfd *fds, u_int nfds, int timeout) */
int
sys_poll(struct shim_frame *f)
{
	int timeout = (int) f->rdx;
	struct timeval tv;

	if (timeout < -1)
		return FBSD_EINVAL;
	if (timeout >= 0) {
		tv.tv_sec = timeout / 1000;
		tv.tv_usec = (timeout % 1000) * 1000;
	}
	return poll_select((struct fbsd_pollfd *) f->rdi,
	    (unsigned int) f->rsi, timeout >= 0 ? &tv : NULL, NULL,
	    &f->result);
}

#define NSEC	1000000000LL

/* Read clock 'id' (a FreeBSD clock) in nanoseconds into 'ns'. */
static int
clock_ns(uint64_t id, int64_t *ns)
{
	struct shim_frame cf;
	int64_t ts[2];
	int r;

	memset(&cf, 0, sizeof(cf));
	cf.rdi = id;
	cf.rsi = (uint64_t) ts;
	if ((r = sys_clock_gettime(&cf)) != 0)
		return r;
	*ns = ts[0] * NSEC + ts[1];
	return 0;
}

/* Sleep 'ns' nanoseconds with select, as in the MINIX libc. If a signal
 * interrupts the sleep, 'rm' (if it is not NULL) gets the remaining time,
 * from CLOCK_MONOTONIC. As on FreeBSD, 'rm' does not change otherwise.
 */
static int
sleep_ns(int64_t ns, int64_t *rm)
{
	struct timeval tv;
	int64_t start = 0, now, left;
	uint64_t res;
	int r;

	if (rm != NULL)
		(void) clock_ns(FBSD_CLOCK_MONOTONIC, &start);
	tv.tv_sec = ns / NSEC;
	tv.tv_usec = (suseconds_t) ((ns % NSEC + 999) / 1000);
	r = vfs_select(0, NULL, NULL, NULL, NULL, &tv, NULL, &res);
	if (r == FBSD_EINTR && rm != NULL) {
		left = 0;
		if (clock_ns(FBSD_CLOCK_MONOTONIC, &now) == 0 &&
		    (left = ns - (now - start)) < 0)
			left = 0;
		rm[0] = left / NSEC;
		rm[1] = left % NSEC;
	}
	return r;
}

static int
bad_timespec(const int64_t *ts)
{
	return ts[0] < 0 || ts[1] < 0 || ts[1] >= NSEC;
}

/* nanosleep(const struct timespec *rqtp, struct timespec *rmtp) */
int
sys_nanosleep(struct shim_frame *f)
{
	const int64_t *ts = (const int64_t *) f->rdi;

	if (ts[1] < 0 || ts[1] >= NSEC)
		return FBSD_EINVAL;
	f->result = 0;
	/* As on FreeBSD, a time before 0 ends at once. */
	if (ts[0] < 0)
		return 0;
	return sleep_ns(ts[0] * NSEC + ts[1], (int64_t *) f->rsi);
}

/* clock_nanosleep(clockid_t clock, int flags, const struct timespec *rqtp,
 * struct timespec *rmtp). With TIMER_ABSTIME, the shim sleeps until
 * 'clock' gets to the time 'rqtp', and does not write 'rmtp'. It returns
 * the error, not -1.
 */
#define FBSD_TIMER_ABSTIME	1

int
sys_clock_nanosleep(struct shim_frame *f)
{
	const int64_t *ts = (const int64_t *) f->rdx;
	int64_t now, ns;
	int r;

	f->result = 0;
	if (bad_timespec(ts))
		return FBSD_EINVAL;
	if (!(f->rsi & FBSD_TIMER_ABSTIME)) {
		if ((r = clock_ns(f->rdi, &now)) != 0)
			return r;
		return sleep_ns(ts[0] * NSEC + ts[1], (int64_t *) f->r10);
	}
	for (;;) {
		if ((r = clock_ns(f->rdi, &now)) != 0)
			return r;
		ns = ts[0] * NSEC + ts[1] - now;
		if (ns <= 0)
			return 0;
		if ((r = sleep_ns(ns, NULL)) != 0)
			return r;
	}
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
 * struct itimerval *ovalue) and getitimer(int which, struct itimerval
 * *value). The numbers of the timers are the same. A FreeBSD struct
 * timeval has a 64-bit tv_usec; the MINIX tv_usec has 32 bits, then 32
 * bits of padding. On little-endian amd64, PM reads the low 32 bits of
 * the FreeBSD tv_usec. After PM writes 'ovalue', the shim sets the high 32
 * bits of each tv_usec. PM checks the addresses (EFAULT).
 */
static int
itimer_call(int which, uint64_t value, uint64_t ovalue, uint64_t *result)
{
	int64_t *fv = (int64_t *) ovalue;
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_itimer.which = which;
	m.m_lc_pm_itimer.value = (vir_bytes) value;
	m.m_lc_pm_itimer.ovalue = (vir_bytes) ovalue;
	if ((r = shim_call(PM_PROC_NR, PM_ITIMER, &m, result)) != 0)
		return r;
	if (fv != NULL) {
		fv[1] = (int32_t) fv[1];	/* it_interval.tv_usec */
		fv[3] = (int32_t) fv[3];	/* it_value.tv_usec */
	}
	return 0;
}

int
sys_setitimer(struct shim_frame *f)
{
	return itimer_call((int) f->rdi, f->rsi, f->rdx, &f->result);
}

int
sys_getitimer(struct shim_frame *f)
{
	return itimer_call((int) f->rdi, 0, f->rsi, &f->result);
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
	(void) vfs_select(0, NULL, NULL, NULL, NULL, &tv, NULL, &res);
	return 0;
}

/* The scheduling policies of FreeBSD. MINIX has one policy for user
 * processes, which is SCHED_OTHER. Its priorities are the nice values, as
 * on FreeBSD; the real-time policies have the priorities 0 to 31.
 */
#define FBSD_SCHED_FIFO		1
#define FBSD_SCHED_OTHER	2
#define FBSD_SCHED_RR		3
#define FBSD_RTP_PRIO_MAX	31
#define FBSD_PRIO_MIN		(-20)
#define FBSD_PRIO_MAX		20
#define FBSD_RR_INTERVAL_NS	100000000	/* the quantum of SCHED_RR */

static int
sched_range(uint64_t policy, int max, uint64_t *res)
{
	switch ((int) policy) {
	case FBSD_SCHED_FIFO:
	case FBSD_SCHED_RR:
		*res = max ? FBSD_RTP_PRIO_MAX : 0;
		return 0;
	case FBSD_SCHED_OTHER:
		*res = (uint64_t) (int64_t) (max ? FBSD_PRIO_MAX :
		    FBSD_PRIO_MIN);
		return 0;
	default:
		return FBSD_EINVAL;
	}
}

/* sched_get_priority_max(int policy) */
int
sys_sched_get_priority_max(struct shim_frame *f)
{
	return sched_range(f->rdi, 1, &f->result);
}

/* sched_get_priority_min(int policy) */
int
sys_sched_get_priority_min(struct shim_frame *f)
{
	return sched_range(f->rdi, 0, &f->result);
}

/* sched_getscheduler(pid_t pid): each process has SCHED_OTHER. */
int
sys_sched_getscheduler(struct shim_frame *f)
{
	if ((int64_t) f->rdi < 0)
		return FBSD_EINVAL;
	f->result = FBSD_SCHED_OTHER;
	return 0;
}

/* sched_getparam(pid_t pid, struct sched_param *param): the priority of
 * SCHED_OTHER, which is 0 as on FreeBSD.
 */
int
sys_sched_getparam(struct shim_frame *f)
{
	int *param = (int *) f->rsi;

	if ((int64_t) f->rdi < 0)
		return FBSD_EINVAL;
	*param = 0;
	f->result = 0;
	return 0;
}

/* sched_setscheduler(pid_t pid, int policy, const struct sched_param *)
 * and sched_setparam(pid_t pid, const struct sched_param *): only
 * SCHED_OTHER with the priority 0. A real-time policy needs privileges
 * that MINIX does not give: EPERM.
 */
static int
sched_set(uint64_t pid, uint64_t policy, const int *param, uint64_t *res)
{
	if ((int64_t) pid < 0)
		return FBSD_EINVAL;
	if ((int) policy == FBSD_SCHED_FIFO || (int) policy == FBSD_SCHED_RR)
		return FBSD_EPERM;
	if ((int) policy != FBSD_SCHED_OTHER || *param != 0)
		return FBSD_EINVAL;
	*res = 0;
	return 0;
}

int
sys_sched_setscheduler(struct shim_frame *f)
{
	return sched_set(f->rdi, f->rsi, (const int *) f->rdx, &f->result);
}

int
sys_sched_setparam(struct shim_frame *f)
{
	return sched_set(f->rdi, FBSD_SCHED_OTHER, (const int *) f->rsi,
	    &f->result);
}

/* sched_rr_get_interval(pid_t pid, struct timespec *interval) */
int
sys_sched_rr_get_interval(struct shim_frame *f)
{
	int64_t *ts = (int64_t *) f->rsi;

	if ((int64_t) f->rdi < 0)
		return FBSD_EINVAL;
	ts[0] = 0;
	ts[1] = FBSD_RR_INTERVAL_NS;
	f->result = 0;
	return 0;
}

/* A FreeBSD struct timespec as a struct timeval, rounded up: the call
 * must not return before the time-out.
 */
static int
timespec_tv(const int64_t *ts, struct timeval *tv)
{
	if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000)
		return FBSD_EINVAL;
	tv->tv_sec = ts[0];
	tv->tv_usec = (suseconds_t) ((ts[1] + 999) / 1000);
	if (tv->tv_usec == 1000000) {
		tv->tv_sec++;
		tv->tv_usec = 0;
	}
	return 0;
}

/* pselect(int nd, fd_set *in, fd_set *ou, fd_set *ex,
 * const struct timespec *ts, const sigset_t *sm)
 */
int
sys_pselect(struct shim_frame *f)
{
	struct timeval tv;
	int r;

	if ((int) f->rdi < 0 || (int) f->rdi > FD_SETSIZE)
		return FBSD_EINVAL;
	if (f->r8 != 0 && (r = timespec_tv((const int64_t *) f->r8, &tv)) != 0)
		return r;
	return vfs_select((int) f->rdi, (void *) f->rsi, (void *) f->rdx,
	    (void *) f->r10, NULL, f->r8 != 0 ? &tv : NULL,
	    (const uint32_t *) f->r9, &f->result);
}

/* ppoll(struct pollfd *fds, u_int nfds, const struct timespec *ts,
 * const sigset_t *set)
 */
int
sys_ppoll(struct shim_frame *f)
{
	struct timeval tv;
	int r;

	if (f->rdx != 0 &&
	    (r = timespec_tv((const int64_t *) f->rdx, &tv)) != 0)
		return r;
	return poll_select((struct fbsd_pollfd *) f->rdi,
	    (unsigned int) f->rsi, f->rdx != 0 ? &tv : NULL,
	    (const uint32_t *) f->r10, &f->result);
}

/* FreeBSD siginfo_t (80 bytes): si_signo, si_errno, si_code, si_pid,
 * si_uid, si_status, si_addr, si_value and a union.
 */
struct fbsd_siginfo {
	int32_t signo;
	int32_t err;
	int32_t code;
	int32_t pid;
	uint32_t uid;
	int32_t status;
	void *addr;
	uint64_t value;
	uint64_t rest[5];
};

static int
sigwait_call(const uint32_t *set, const int64_t *ts, uint64_t *signo)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_sigwait.set.__bits[0] = set[0] & SIGSET_SAME;
	if (ts != NULL) {
		if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000)
			return FBSD_EINVAL;
		m.m_lc_pm_sigwait.flags = PM_SIGWAIT_TIMEOUT;
		m.m_lc_pm_sigwait.sec = ts[0];
		m.m_lc_pm_sigwait.nsec = (long) ts[1];
	}
	return shim_call(PM_PROC_NR, PM_SIGTIMEDWAIT, &m, signo);
}

/* sigtimedwait(const sigset_t *set, siginfo_t *info,
 * const struct timespec *timeout). The signal numbers 1 to 31 are the
 * same. PM gives only the number of the signal.
 */
int
sys_sigtimedwait(struct shim_frame *f)
{
	struct fbsd_siginfo *info = (struct fbsd_siginfo *) f->rsi;
	int r;

	if ((r = sigwait_call((const uint32_t *) f->rdi,
	    (const int64_t *) f->rdx, &f->result)) != 0)
		return r;
	if (info != NULL) {
		memset(info, 0, sizeof(*info));
		info->signo = (int32_t) f->result;
	}
	return 0;
}

/* sigwaitinfo(const sigset_t *set, siginfo_t *info) */
int
sys_sigwaitinfo(struct shim_frame *f)
{
	f->rdx = 0;
	return sys_sigtimedwait(f);
}

/* sigwait(const sigset_t *set, int *sig): the call returns the error as
 * its value.
 */
int
sys_sigwait(struct shim_frame *f)
{
	uint64_t signo;
	int r;

	if ((r = sigwait_call((const uint32_t *) f->rdi, NULL, &signo)) == 0)
		*(int *) f->rsi = (int) signo;
	f->result = (uint64_t) r;
	return 0;
}
