/*
 * Process, thread, signal and time calls of the FreeBSD shim.
 */
#include "shim.h"

#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/sys_config.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/syslimits.h>
#include <signal.h>
#include <time.h>

int
sys_exit(struct shim_frame *f)
{
	message m;
	uint64_t res;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_exit.status = (int) f->rdi;
	(void) shim_call(PM_PROC_NR, PM_EXIT, &m, &res);
	shim_abort("exit returned\n");
}

int
sys_getpid(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	return shim_call(PM_PROC_NR, PM_GETPID, &m, &f->result);
}

int
sys_getppid(struct shim_frame *f)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	if ((r = shim_call(PM_PROC_NR, PM_GETPID, &m, &f->result)) == 0)
		f->result = m.m_pm_lc_getpid.parent_pid;
	return r;
}

int
sys_getuid(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	return shim_call(PM_PROC_NR, PM_GETUID, &m, &f->result);
}

int
sys_geteuid(struct shim_frame *f)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	if ((r = shim_call(PM_PROC_NR, PM_GETUID, &m, &f->result)) == 0)
		f->result = m.m_pm_lc_getuid.euid;
	return r;
}

int
sys_getgid(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	return shim_call(PM_PROC_NR, PM_GETGID, &m, &f->result);
}

int
sys_getegid(struct shim_frame *f)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	if ((r = shim_call(PM_PROC_NR, PM_GETGID, &m, &f->result)) == 0)
		f->result = m.m_pm_lc_getgid.egid;
	return r;
}

/* getresuid(uid_t *ruid, uid_t *euid, uid_t *suid) and getresgid. The
 * saved id is the effective id: MINIX does not keep a different value.
 */
static int
getres(int call, struct shim_frame *f)
{
	message m;
	uint64_t real;
	uint32_t eff;
	int r;

	memset(&m, 0, sizeof(m));
	if ((r = shim_call(PM_PROC_NR, call, &m, &real)) != 0)
		return r;
	eff = call == PM_GETUID ? (uint32_t) m.m_pm_lc_getuid.euid :
	    (uint32_t) m.m_pm_lc_getgid.egid;
	if (f->rdi != 0)
		*(uint32_t *) f->rdi = (uint32_t) real;
	if (f->rsi != 0)
		*(uint32_t *) f->rsi = eff;
	if (f->rdx != 0)
		*(uint32_t *) f->rdx = eff;
	f->result = 0;
	return 0;
}

int
sys_getresuid(struct shim_frame *f)
{
	return getres(PM_GETUID, f);
}

int
sys_getresgid(struct shim_frame *f)
{
	return getres(PM_GETGID, f);
}

int
sys_issetugid(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	return shim_call(PM_PROC_NR, PM_ISSETUGID, &m, &f->result);
}

static int
fbsd_sig(uint64_t sig)
{
	return sig <= FBSD_SIG_LAST_SAME ? (int) sig : -1;
}

/* kill(pid_t pid, int sig) */
int
sys_kill(struct shim_frame *f)
{
	message m;
	int sig;

	if ((sig = fbsd_sig(f->rsi)) < 0)
		return FBSD_EINVAL;
	memset(&m, 0, sizeof(m));
	m.m_lc_pm_sig.pid = (pid_t) f->rdi;
	m.m_lc_pm_sig.nr = sig;
	return shim_call(PM_PROC_NR, PM_KILL, &m, &f->result);
}

/* sigprocmask(int how, const sigset_t *set, sigset_t *oset). The values of
 * 'how' are the same.
 */
int
sys_sigprocmask(struct shim_frame *f)
{
	const uint32_t *set = (const uint32_t *) f->rsi;
	uint32_t *oset = (uint32_t *) f->rdx;
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	if (set == NULL) {
		m.m_lc_pm_sigset.how = SIG_INQUIRE;
	} else {
		m.m_lc_pm_sigset.how = (int) f->rdi;
		m.m_lc_pm_sigset.set.__bits[0] = set[0] & SIGSET_SAME;
	}
	if ((r = shim_call(PM_PROC_NR, PM_SIGPROCMASK, &m, &f->result)) != 0)
		return r;
	if (oset != NULL) {
		memset(oset, 0, 4 * sizeof(uint32_t));
		oset[0] = m.m_pm_lc_sigset.set.__bits[0] & SIGSET_SAME;
	}
	f->result = 0;
	return 0;
}

#define FBSD_CLOCK_SECOND	13

/* The MINIX clock of a FreeBSD clock: REALTIME (0) and MONOTONIC (4 on
 * FreeBSD, 3 on MINIX), with the FAST, PRECISE and UPTIME forms, and
 * SECOND (the REALTIME seconds), which time(3) uses.
 */
static int
clock_in(uint64_t id)
{
	switch (id) {
	case 0:				/* CLOCK_REALTIME */
	case FBSD_CLOCK_SECOND:
	case 9:				/* CLOCK_REALTIME_PRECISE */
	case 10:			/* CLOCK_REALTIME_FAST */
		return CLOCK_REALTIME;
	case 4:				/* CLOCK_MONOTONIC */
	case 11:			/* CLOCK_MONOTONIC_PRECISE */
	case 12:			/* CLOCK_MONOTONIC_FAST */
	case 5:				/* CLOCK_UPTIME */
	case 7:				/* CLOCK_UPTIME_PRECISE */
	case 8:				/* CLOCK_UPTIME_FAST */
		return CLOCK_MONOTONIC;
	default:
		return -1;
	}
}

static int
clock_call(int call, struct shim_frame *f)
{
	int64_t *ts = (int64_t *) f->rsi;
	message m;
	int r, id;

	if ((id = clock_in(f->rdi)) < 0)
		return FBSD_EINVAL;
	memset(&m, 0, sizeof(m));
	m.m_lc_pm_time.clk_id = id;
	if ((r = shim_call(PM_PROC_NR, call, &m, &f->result)) != 0)
		return r;
	if (ts != NULL) {
		ts[0] = m.m_pm_lc_time.sec;
		ts[1] = f->rdi == FBSD_CLOCK_SECOND ? 0 : m.m_pm_lc_time.nsec;
	}
	f->result = 0;
	return 0;
}

/* clock_gettime(clockid_t id, struct timespec *ts) */
int
sys_clock_gettime(struct shim_frame *f)
{
	return clock_call(PM_CLOCK_GETTIME, f);
}

/* clock_getres(clockid_t id, struct timespec *ts) */
int
sys_clock_getres(struct shim_frame *f)
{
	return clock_call(PM_CLOCK_GETRES, f);
}

/* gettimeofday(struct timeval *tv, struct timezone *tz) */
int
sys_gettimeofday(struct shim_frame *f)
{
	int64_t *tv = (int64_t *) f->rdi;
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	if ((r = shim_call(PM_PROC_NR, PM_GETTIMEOFDAY, &m, &f->result)) != 0)
		return r;
	if (tv != NULL) {
		tv[0] = m.m_pm_lc_time.sec;
		tv[1] = m.m_pm_lc_time.nsec / 1000;
	}
	if (f->rsi != 0)
		memset((void *) f->rsi, 0, 2 * sizeof(int));
	f->result = 0;
	return 0;
}

/* getrlimit(int resource, struct rlimit *rlp). The numbers 0 to 10 of the
 * resources are the same; FreeBSD has more (11 to 14), with no limit on
 * MINIX. PM keeps RLIMIT_CORE and VFS keeps RLIMIT_NOFILE. The other
 * limits are fixed, as in getrlimit(2) of the MINIX libc.
 */
#define FBSD_RLIM_NLIMITS	15
#define FBSD_RLIM_INFINITY	0x7fffffffffffffffLL

int
sys_getrlimit(struct shim_frame *f)
{
	int64_t *rl = (int64_t *) f->rsi;
	message m;
	int64_t limit;
	int r;

	memset(&m, 0, sizeof(m));
	switch (f->rdi) {
	case RLIMIT_CORE:
		m.m_lc_pm_rlimit.resource = RLIMIT_CORE;
		if ((r = shim_call(PM_PROC_NR, PM_RLIMIT, &m,
		    &f->result)) != 0)
			return r;
		rl[0] = m.m_lc_pm_rlimit.cur;
		rl[1] = m.m_lc_pm_rlimit.max;
		f->result = 0;
		return 0;
	case RLIMIT_NOFILE:
		m.m_lc_vfs_rlimit.resource = RLIMIT_NOFILE;
		if ((r = shim_call(VFS_PROC_NR, VFS_RLIMIT, &m,
		    &f->result)) != 0)
			return r;
		rl[0] = m.m_lc_vfs_rlimit.cur;
		rl[1] = m.m_lc_vfs_rlimit.max;
		f->result = 0;
		return 0;
	case RLIMIT_STACK:
		limit = DEFAULT_STACK_LIMIT;
		break;
	case RLIMIT_NPROC:
		limit = CHILD_MAX;
		break;
	default:
		if (f->rdi >= FBSD_RLIM_NLIMITS)
			return FBSD_EINVAL;
		limit = FBSD_RLIM_INFINITY;
		break;
	}
	rl[0] = rl[1] = limit;
	return 0;
}

/* sysarch(int op, char *parms) */
#define FBSD_AMD64_GET_FSBASE	128
#define FBSD_AMD64_SET_FSBASE	129

int
sys_sysarch(struct shim_frame *f)
{
	message m;
	uint64_t base;

	switch (f->rdi) {
	case FBSD_AMD64_SET_FSBASE:
		memset(&m, 0, sizeof(m));
		m.m_lc_pm_settls.base = *(const vir_bytes *) f->rsi;
#ifdef SHIM_TRACE
		shim_tls_set = 1;
#endif
		return shim_call(PM_PROC_NR, PM_SETTLS, &m, &f->result);
	case FBSD_AMD64_GET_FSBASE:
		/* The TCB of FreeBSD starts with its own address. */
		__asm__ volatile("movq %%fs:0, %0" : "=r" (base));
		*(uint64_t *) f->rsi = base;
		f->result = 0;
		return 0;
	default:
		return FBSD_EINVAL;
	}
}

/* cpuset_getaffinity(cpulevel_t level, cpuwhich_t which, id_t id,
 * size_t setsize, cpuset_t *mask). MINIX does not bind processes to CPUs:
 * the set of each process and thread has all CPUs.
 */
int
sys_cpuset_getaffinity(struct shim_frame *f)
{
	static const int name[2] = { CTL_HW, HW_NCPU };
	uint8_t *mask = (uint8_t *) f->r8;
	size_t size = f->r10, len;
	message m;
	uint64_t res;
	int ncpu = 1, i, r;

	memset(&m, 0, sizeof(m));
	len = sizeof(ncpu);
	m.m_lc_mib_sysctl.oldp = (vir_bytes) &ncpu;
	m.m_lc_mib_sysctl.oldlen = len;
	m.m_lc_mib_sysctl.namelen = 2;
	m.m_lc_mib_sysctl.namep = (vir_bytes) name;
	memcpy(m.m_lc_mib_sysctl.name, name, sizeof(name));
	if ((r = shim_call(MIB_PROC_NR, MIB_SYSCTL, &m, &res)) != 0)
		return r;
	if (size < (size_t) (ncpu + 7) / 8)
		return FBSD_ERANGE;
	memset(mask, 0, size);
	for (i = 0; i < ncpu; i++)
		mask[i / 8] |= 1 << (i % 8);
	f->result = 0;
	return 0;
}

/* setrlimit(int resource, const struct rlimit *rlp). PM keeps RLIMIT_CORE
 * and VFS keeps RLIMIT_NOFILE. The other limits are fixed: the call
 * succeeds without an effect, as in setrlimit(2) of the MINIX libc.
 */
int
sys_setrlimit(struct shim_frame *f)
{
	const int64_t *rl = (const int64_t *) f->rsi;
	message m;

	memset(&m, 0, sizeof(m));
	switch (f->rdi) {
	case RLIMIT_CORE:
		m.m_lc_pm_rlimit.resource = RLIMIT_CORE;
		m.m_lc_pm_rlimit.cur = rl[0];
		m.m_lc_pm_rlimit.max = rl[1];
		m.m_lc_pm_rlimit.set = 1;
		return shim_call(PM_PROC_NR, PM_RLIMIT, &m, &f->result);
	case RLIMIT_NOFILE:
		m.m_lc_vfs_rlimit.resource = RLIMIT_NOFILE;
		m.m_lc_vfs_rlimit.cur = rl[0];
		m.m_lc_vfs_rlimit.max = rl[1];
		m.m_lc_vfs_rlimit.set = 1;
		return shim_call(VFS_PROC_NR, VFS_RLIMIT, &m, &f->result);
	default:
		if (f->rdi >= FBSD_RLIM_NLIMITS)
			return FBSD_EINVAL;
		break;
	}
	f->result = 0;
	return 0;
}

/* getrusage(int who, struct rusage *rusage). struct rusage (two struct
 * timeval and 14 longs) and the values of 'who' are the same.
 */
int
sys_getrusage(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_rusage.who = (int) f->rdi;
	m.m_lc_pm_rusage.addr = (vir_bytes) f->rsi;
	return shim_call(PM_PROC_NR, PM_GETRUSAGE, &m, &f->result);
}

#define FBSD_SIGQUEUE_TID	0x80000000U

/* sigqueue(pid_t pid, int signo, const union sigval value): kill, or
 * thr_kill if signo has __SIGQUEUE_TID (pthread_sigqueue(3)). The
 * receiver does not get the value: MINIX has no queued signals.
 */
int
sys_sigqueue(struct shim_frame *f)
{
	struct shim_frame tf;
	int r;

	if (!((uint32_t) f->rsi & FBSD_SIGQUEUE_TID))
		return sys_kill(f);
	tf = *f;
	tf.rsi = (uint32_t) f->rsi & ~FBSD_SIGQUEUE_TID;
	r = sys_thr_kill(&tf);
	f->result = tf.result;
	return r;
}

/* getdtablesize(void): the soft limit of RLIMIT_NOFILE */
int
sys_getdtablesize(struct shim_frame *f)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_rlimit.resource = RLIMIT_NOFILE;
	if ((r = shim_call(VFS_PROC_NR, VFS_RLIMIT, &m, &f->result)) != 0)
		return r;
	f->result = (uint64_t) m.m_lc_vfs_rlimit.cur;
	return 0;
}

/* setuid, seteuid, setgid and setegid */
static int
set_id(int call, uint64_t id, uint64_t *result)
{
	message m;

	memset(&m, 0, sizeof(m));
	if (call == PM_SETUID || call == PM_SETEUID)
		m.m_lc_pm_setuid.uid = (uid_t) id;
	else
		m.m_lc_pm_setgid.gid = (gid_t) id;
	return shim_call(PM_PROC_NR, call, &m, result);
}

int
sys_setuid(struct shim_frame *f)
{
	return set_id(PM_SETUID, f->rdi, &f->result);
}

int
sys_seteuid(struct shim_frame *f)
{
	return set_id(PM_SETEUID, f->rdi, &f->result);
}

int
sys_setgid(struct shim_frame *f)
{
	return set_id(PM_SETGID, f->rdi, &f->result);
}

int
sys_setegid(struct shim_frame *f)
{
	return set_id(PM_SETEGID, f->rdi, &f->result);
}

/* setresuid(uid_t ruid, uid_t euid, uid_t suid) and setreuid, and the gid
 * forms. MINIX has no separate saved id: a new real id goes with setuid
 * (which sets all ids for root), then a different effective id with
 * seteuid. (uid_t) -1 keeps an id.
 */
static int
set_res(int uid, uint64_t r, uint64_t e, uint64_t *result)
{
	uint32_t real = (uint32_t) r, eff = (uint32_t) e;
	int rc;

	if (real != (uint32_t) -1) {
		if ((rc = set_id(uid ? PM_SETUID : PM_SETGID, real,
		    result)) != 0)
			return rc;
	}
	if (eff != (uint32_t) -1 && (real == (uint32_t) -1 || eff != real))
		return set_id(uid ? PM_SETEUID : PM_SETEGID, eff, result);
	*result = 0;
	return 0;
}

int
sys_setresuid(struct shim_frame *f)
{
	return set_res(1, f->rdi, f->rsi, &f->result);
}

int
sys_setresgid(struct shim_frame *f)
{
	return set_res(0, f->rdi, f->rsi, &f->result);
}

/* setgroups(int ngroups, const gid_t *gidset) */
int
sys_setgroups(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_groups.ptr = (vir_bytes) f->rsi;
	m.m_lc_pm_groups.num = (int) f->rdi;
	return shim_call(PM_PROC_NR, PM_SETGROUPS, &m, &f->result);
}
