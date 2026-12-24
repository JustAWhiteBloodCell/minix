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

/* utrace(const void *addr, size_t len): the records go to ktrace(1) on
 * FreeBSD. The shim has no ktrace and drops them. With SHIM_TRACE it
 * writes the records of the run-time linker (LD_UTRACE): the event, the
 * address and the path of the object.
 */
int
sys_utrace(struct shim_frame *f)
{
#ifdef SHIM_TRACE
	const struct {
		char sig[4];
		int event;
		void *handle;
		void *mapbase;
		size_t mapsize;
		int refcnt;
		char name[1024];
	} *ut = (const void *) f->rdi;

	if (f->rsi == sizeof(*ut) && ut->sig[0] == 'R' &&
	    ut->sig[1] == 'T' && ut->sig[2] == 'L' && ut->sig[3] == 'D')
		shim_log_utrace(ut->event, (uint64_t) ut->mapbase, ut->name);
#endif
	f->result = 0;
	return 0;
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

#define FBSD_CLOCK_SECOND		13
#define FBSD_CLOCK_THREAD_CPUTIME_ID	14
#define FBSD_CLOCK_PROCESS_CPUTIME_ID	15
/* The CPU clock of a process or a thread (clock_getcpuclockid2) */
#define FBSD_CPUCLOCK_BIT		0x80000000U
#define FBSD_CPUCLOCK_PROCESS_BIT	0x40000000U
#define FBSD_CPUCLOCK_ID_MASK		0x3fffffffU
#define FBSD_CPUCLOCK_WHICH_PID		0
#define FBSD_CPUCLOCK_WHICH_TID		1

/* The MINIX clock of a FreeBSD clock: REALTIME (0) and MONOTONIC (4 on
 * FreeBSD, 3 on MINIX), with the FAST, PRECISE and UPTIME forms, SECOND
 * (the REALTIME seconds), which time(3) uses, and the CPU clocks. The CPU
 * clock of a thread of MINIX has the low bits of the thread ID.
 */
static int
clock_in(uint64_t id)
{
	uint32_t sel = (uint32_t) id & FBSD_CPUCLOCK_ID_MASK;

	if ((uint32_t) id & FBSD_CPUCLOCK_BIT) {
		if (id > 0xffffffffU || sel > __CLOCK_CPUTIME_MASK)
			return -1;
		return (int) (((uint32_t) id & FBSD_CPUCLOCK_PROCESS_BIT) ?
		    CLOCK_PROCESS_CPUTIME_ID | sel :
		    CLOCK_THREAD_CPUTIME_ID | (sel & __CLOCK_CPUTIME_MASK));
	}
	switch (id) {
	case FBSD_CLOCK_THREAD_CPUTIME_ID:
		return CLOCK_THREAD_CPUTIME_ID;
	case FBSD_CLOCK_PROCESS_CPUTIME_ID:
		return CLOCK_PROCESS_CPUTIME_ID;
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

/* clock_getcpuclockid2(id_t id, int which, clockid_t *clock_id). The ID 0
 * is the caller. The clock of a process or thread that does not exist
 * gives ESRCH.
 */
int
sys_clock_getcpuclockid2(struct shim_frame *f)
{
	struct shim_frame cf;
	int64_t ts[2];
	uint32_t clk;
	long tid = 0;
	int r;

	if ((int64_t) f->rdi < 0 || f->rdi > FBSD_CPUCLOCK_ID_MASK)
		return FBSD_ESRCH;
	switch ((int) f->rsi) {
	case FBSD_CPUCLOCK_WHICH_PID:
		memset(&cf, 0, sizeof(cf));
		if (f->rdi == 0 && (r = sys_getpid(&cf)) != 0)
			return r;
		clk = FBSD_CPUCLOCK_BIT | FBSD_CPUCLOCK_PROCESS_BIT |
		    (uint32_t) (f->rdi != 0 ? f->rdi : cf.result);
		break;
	case FBSD_CPUCLOCK_WHICH_TID:
		memset(&cf, 0, sizeof(cf));
		cf.rdi = (uint64_t) &tid;
		if (f->rdi == 0 && (r = sys_thr_self(&cf)) != 0)
			return r;
		clk = FBSD_CPUCLOCK_BIT | (uint32_t) (f->rdi != 0 ? f->rdi :
		    (uint64_t) tid);
		break;
	default:
		return FBSD_EINVAL;
	}
	memset(&cf, 0, sizeof(cf));
	cf.rdi = clk;
	cf.rsi = (uint64_t) ts;
	if ((r = sys_clock_gettime(&cf)) != 0)
		return r == FBSD_EINVAL ? FBSD_ESRCH : r;
	*(uint32_t *) f->rdx = clk;
	f->result = 0;
	return 0;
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
#define FBSD_AMD64_GET_GSBASE	130
#define FBSD_AMD64_SET_GSBASE	131

int
sys_sysarch(struct shim_frame *f)
{
	message m;
	uint64_t base;
	int r;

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
	case FBSD_AMD64_SET_GSBASE:
	case FBSD_AMD64_GET_GSBASE:
		/* The sandbox of Firefox (wasm2c) puts the base of the
		 * memory of WebAssembly in %gs.
		 */
		memset(&m, 0, sizeof(m));
		if (f->rdi == FBSD_AMD64_SET_GSBASE) {
			m.m_lc_pm_settls.base = *(const vir_bytes *) f->rsi;
			m.m_lc_pm_settls.which = SETTLS_GS;
		} else
			m.m_lc_pm_settls.which = SETTLS_GET_GS;
		if ((r = shim_call(PM_PROC_NR, PM_SETTLS, &m, &f->result)) != 0)
			return r;
		if (f->rdi == FBSD_AMD64_GET_GSBASE)
			*(uint64_t *) f->rsi = m.m_lc_pm_settls.base;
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

/* sigqueue(pid_t pid, int signo, const union sigval value): send signal
 * 'signo' with 'value' for si_value. With __SIGQUEUE_TID in 'signo', 'pid'
 * is a thread of the caller's process (pthread_sigqueue(3)).
 */
int
sys_sigqueue(struct shim_frame *f)
{
	uint32_t fsig = (uint32_t) f->rsi;
	message m;
	int sig;

	if ((sig = fbsd_sig(fsig & ~FBSD_SIGQUEUE_TID)) < 0)
		return FBSD_EINVAL;
	memset(&m, 0, sizeof(m));
	m.m_lc_pm_sigqueue.pid = (pid_t) f->rdi;
	m.m_lc_pm_sigqueue.nr = sig;
	m.m_lc_pm_sigqueue.value = (int64_t) f->rdx;
	if (fsig & FBSD_SIGQUEUE_TID) {
		m.m_lc_pm_sigqueue.lwp = (int) f->rdi;
		m.m_lc_pm_sigqueue.flags = PM_SIGQUEUE_LWP;
	}
	return shim_call(PM_PROC_NR, PM_SIGQUEUE, &m, &f->result);
}

/* procctl(2): the commands and the structures of the reaper. */
#define FBSD_P_PID			0
#define FBSD_PROC_REAP_ACQUIRE		2
#define FBSD_PROC_REAP_RELEASE		3
#define FBSD_PROC_REAP_STATUS		4
#define FBSD_PROC_REAP_KILL		6
#define FBSD_REAPER_STATUS_OWNED	0x00000001
#define FBSD_REAPER_STATUS_REALINIT	0x00000002
#define FBSD_REAPER_KILL_CHILDREN	0x00000001
#define FBSD_REAPER_KILL_SUBTREE	0x00000002

struct fbsd_reaper_status {
	uint32_t rs_flags;
	uint32_t rs_children;
	uint32_t rs_descendants;
	int32_t rs_reaper;
	int32_t rs_pid;
	uint32_t rs_pad0[15];
};

struct fbsd_reaper_kill {
	int32_t rk_sig;
	uint32_t rk_flags;
	int32_t rk_subtree;
	uint32_t rk_killed;
	int32_t rk_fpid;
	uint32_t rk_pad0[15];
};

/* procctl(idtype_t idtype, id_t id, int cmd, void *data). The commands of
 * the reaper for the caller's own process go to PM. FreeBSD gives EINVAL
 * for a command that it does not know: the shim does this for the other
 * commands too.
 */
int
sys_procctl(struct shim_frame *f)
{
	struct fbsd_reaper_status *rs = (struct fbsd_reaper_status *) f->r10;
	struct fbsd_reaper_kill *rk = (struct fbsd_reaper_kill *) f->r10;
	struct pm_reaper_info ri;
	message m;
	uint64_t res;
	int r, sig;

	if ((int) f->rdi != FBSD_P_PID)
		return FBSD_EINVAL;
	if ((pid_t) f->rsi != 0) {
		struct shim_frame pf;

		memset(&pf, 0, sizeof(pf));
		if ((r = sys_getpid(&pf)) != 0)
			return r;
		if ((pid_t) f->rsi != (pid_t) pf.result)
			return FBSD_EINVAL;
	}
	memset(&m, 0, sizeof(m));
	memset(&ri, 0, sizeof(ri));
	m.m_lc_pm_reaper.addr = (vir_bytes) &ri;
	switch ((int) f->rdx) {
	case FBSD_PROC_REAP_ACQUIRE:
		m.m_lc_pm_reaper.op = PM_REAPER_ACQUIRE;
		break;
	case FBSD_PROC_REAP_RELEASE:
		m.m_lc_pm_reaper.op = PM_REAPER_RELEASE;
		break;
	case FBSD_PROC_REAP_STATUS:
		m.m_lc_pm_reaper.op = PM_REAPER_STATUS;
		break;
	case FBSD_PROC_REAP_KILL:
		if (rk->rk_flags & ~(FBSD_REAPER_KILL_CHILDREN |
		    FBSD_REAPER_KILL_SUBTREE))
			return FBSD_EINVAL;
		if (rk->rk_flags & FBSD_REAPER_KILL_SUBTREE)
			return FBSD_EINVAL;
		if ((sig = fbsd_sig((uint64_t) rk->rk_sig)) <= 0)
			return FBSD_EINVAL;
		m.m_lc_pm_reaper.op = PM_REAPER_KILL;
		m.m_lc_pm_reaper.sig = sig;
		if (rk->rk_flags & FBSD_REAPER_KILL_CHILDREN)
			m.m_lc_pm_reaper.flags = PM_REAPER_CHILDREN;
		break;
	default:
		return FBSD_EINVAL;
	}
	if ((r = shim_call(PM_PROC_NR, PM_REAPER, &m, &res)) != 0)
		return r;
	switch ((int) f->rdx) {
	case FBSD_PROC_REAP_STATUS:
		memset(rs, 0, sizeof(*rs));
		rs->rs_flags = (ri.ri_owned ? FBSD_REAPER_STATUS_OWNED : 0) |
		    (ri.ri_init ? FBSD_REAPER_STATUS_REALINIT : 0);
		rs->rs_children = (uint32_t) ri.ri_children;
		rs->rs_descendants = (uint32_t) ri.ri_descendants;
		rs->rs_reaper = ri.ri_reaper;
		rs->rs_pid = ri.ri_pid;
		break;
	case FBSD_PROC_REAP_KILL:
		rk->rk_killed = (uint32_t) ri.ri_killed;
		rk->rk_fpid = ri.ri_fpid;
		if (ri.ri_killed == 0) {
			f->result = 0;
			return FBSD_ESRCH;
		}
		break;
	}
	f->result = 0;
	return 0;
}

#define FBSD_KENV_GET		0
#define FBSD_KENV_SET		1
#define FBSD_KENV_UNSET		2
#define FBSD_KENV_DUMP		3
#define FBSD_KENV_DUMP_LOADER	4
#define FBSD_KENV_DUMP_STATIC	5

/* kenv(int action, const char *name, char *value, int len): the kernel
 * environment of the boot loader. MINIX has none: the environment is
 * empty, and a change gives EPERM.
 */
int
sys_kenv(struct shim_frame *f)
{
	switch ((int) f->rdi) {
	case FBSD_KENV_GET:
		return FBSD_ENOENT;
	case FBSD_KENV_DUMP:
	case FBSD_KENV_DUMP_LOADER:
	case FBSD_KENV_DUMP_STATIC:
		f->result = 0;
		return 0;
	case FBSD_KENV_SET:
	case FBSD_KENV_UNSET:
		return FBSD_EPERM;
	default:
		return FBSD_EINVAL;
	}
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

/* getpriority(int which, int who) and setpriority(int which, int who,
 * int prio). The PRIO_* values are the same. PM gives the priority plus
 * 20 (-PRIO_MIN), so that the result is not below 0. As on FreeBSD,
 * setpriority sets a priority out of the range -20 to 20 to the nearest
 * limit; PM gives EINVAL for it.
 */
int
sys_getpriority(struct shim_frame *f)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_priority.which = (int) f->rdi;
	m.m_lc_pm_priority.who = (int) f->rsi;
	if ((r = shim_call(PM_PROC_NR, PM_GETPRIORITY, &m, &f->result)) != 0)
		return r;
	f->result = (uint64_t) (int64_t) ((int) f->result - 20);
	return 0;
}

int
sys_setpriority(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_priority.which = (int) f->rdi;
	m.m_lc_pm_priority.who = (int) f->rsi;
	m.m_lc_pm_priority.prio = (int) f->rdx < -20 ? -20 :
	    (int) f->rdx > 20 ? 20 : (int) f->rdx;
	return shim_call(PM_PROC_NR, PM_SETPRIORITY, &m, &f->result);
}
