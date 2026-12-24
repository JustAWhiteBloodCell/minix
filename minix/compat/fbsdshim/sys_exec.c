/*
 * fork, execve, wait4 and the process group calls of the FreeBSD shim.
 */
#include "shim.h"

#include <sys/exec.h>
#include <sys/exec_elf.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/const.h>
#include <minix/param.h>
#include <minix/type.h>
#include <limits.h>

/* fork(void). As on FreeBSD, %rdx is 1 in the child and 0 in the parent:
 * rfork_thread(3) uses it.
 */
int
sys_fork(struct shim_frame *f)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	if ((r = shim_call(PM_PROC_NR, PM_FORK, &m, &f->result)) == 0)
		f->result2 = f->result == 0;
	return r;
}

#define FBSD_RFFDG	(1 << 2)
#define FBSD_RFPROC	(1 << 4)
#define FBSD_RFNOWAIT	(1 << 6)
#define FBSD_RFSPAWN	(1U << 31)

/* rfork(int flags): the forms that make a new process with a copy of the
 * descriptors, as fork. RFSPAWN (posix_spawn(3)) is a vfork on FreeBSD;
 * a copy of the memory is a correct vfork, but the parent does not see
 * the error that the child writes when its exec fails: the child exits
 * with status 127.
 */
int
sys_rfork(struct shim_frame *f)
{
	uint64_t flags = f->rdi;

	if (flags != FBSD_RFSPAWN && (flags & ~(uint64_t) FBSD_RFNOWAIT) !=
	    (FBSD_RFPROC | FBSD_RFFDG))
		return FBSD_EINVAL;
	return sys_fork(f);
}

/* The frame of a new program, as minix_stack_fill() of the MINIX libc
 * makes it: argc, argv, envp, room for the aux vector and the name of the
 * program, the strings, and struct ps_strings at the top.
 */
#define FRAME_MIN	(sizeof(char *) + 2 * sizeof(void *) + \
	sizeof(AuxInfo) * PMEF_AUXVECTORS + PMEF_EXECNAMELEN1 + \
	sizeof(struct ps_strings))


static vir_bytes
user_sp(void)
{
	static vir_bytes sp;
	struct minix_kerninfo *ki;

	if (sp == 0) {
		ki = shim_kerninfo();
		sp = ki->kuserinfo->kui_user_sp;
	}
	return sp;
}

/* execve(const char *fname, char **argv, char **envv). A program with an
 * absolute path in FBSD_ROOT runs before the program of MINIX with that
 * path.
 */
int
sys_execve(struct shim_frame *f)
{
	const char *path = (const char *) f->rdi;
	char *const *argv = (char *const *) f->rsi;
	char *const *envp = (char *const *) f->rdx;
	char cpath[PATH_MAX];
	size_t size = FRAME_MIN, n, rlen, plen;
	int argc = 0, envc = 0, r, i;
	char *frame, *fp, **fpw, *strings;
	struct ps_strings *psp;
	vir_bytes vsp, buf;
	struct shim_frame mf;
	message m;
	uint64_t res;

	for (i = 0; argv != NULL && argv[i] != NULL; i++, argc++)
		size += sizeof(char *) + strlen(argv[i]) + 1;
	for (i = 0; envp != NULL && envp[i] != NULL; i++, envc++)
		size += sizeof(char *) + strlen(envp[i]) + 1;
	size = (size + sizeof(void *) - 1) & ~(sizeof(void *) - 1);
	if (size > ARG_MAX)
		return FBSD_E2BIG;

	memset(&mf, 0, sizeof(mf));
	mf.rsi = size;
	mf.rdx = PROT_READ | PROT_WRITE;
	mf.r10 = 0x1000 | 0x0002;		/* MAP_ANON | MAP_PRIVATE */
	mf.r8 = (uint64_t) -1;
	if ((r = sys_mmap(&mf)) != 0)
		return r;
	buf = mf.result;
	frame = (char *) buf;

	vsp = user_sp() - size;
	fpw = (char **) frame;
	*fpw++ = (char *) (intptr_t) argc;
	strings = frame + (FRAME_MIN - sizeof(struct ps_strings)) +
	    (envc + argc) * sizeof(char *);
	fp = strings;
	for (i = 0; i < argc; i++) {
		n = strlen(argv[i]) + 1;
		*fpw++ = (char *) (vsp + (fp - frame));
		memcpy(fp, argv[i], n);
		fp += n;
	}
	*fpw++ = NULL;
	for (i = 0; i < envc; i++) {
		n = strlen(envp[i]) + 1;
		*fpw++ = (char *) (vsp + (fp - frame));
		memcpy(fp, envp[i], n);
		fp += n;
	}
	*fpw++ = NULL;
	memset(fpw, 0, strings - (char *) fpw);
	while ((size_t) fp % sizeof(void *))
		*fp++ = 0;
	psp = (struct ps_strings *) fp;
	psp->ps_argvstr = (char **) (vsp + sizeof(char *));
	psp->ps_nargvstr = argc;
	psp->ps_envstr = psp->ps_argvstr + argc + 1;
	psp->ps_nenvstr = envc;

	r = FBSD_ENOENT;
	rlen = sizeof(FBSD_ROOT) - 1;
	plen = strlen(path);
	if (path[0] == '/' && rlen + plen < sizeof(cpath)) {
		memcpy(cpath, FBSD_ROOT, rlen);
		memcpy(cpath + rlen, path, plen + 1);
		memset(&m, 0, sizeof(m));
		m.m_lc_pm_exec.name = (vir_bytes) cpath;
		m.m_lc_pm_exec.namelen = rlen + plen + 1;
		m.m_lc_pm_exec.frame = buf;
		m.m_lc_pm_exec.framelen = size;
		m.m_lc_pm_exec.ps_str = vsp + ((char *) psp - frame);
		r = shim_call(PM_PROC_NR, PM_EXEC, &m, &res);
	}
	if (r == FBSD_ENOENT || r == FBSD_ENOTDIR) {
		memset(&m, 0, sizeof(m));
		m.m_lc_pm_exec.name = (vir_bytes) path;
		m.m_lc_pm_exec.namelen = plen + 1;
		m.m_lc_pm_exec.frame = buf;
		m.m_lc_pm_exec.framelen = size;
		m.m_lc_pm_exec.ps_str = vsp + ((char *) psp - frame);
		r = shim_call(PM_PROC_NR, PM_EXEC, &m, &res);
	}

	mf.rdi = buf;
	mf.rsi = size;
	(void) sys_munmap(&mf);
	return r;
}

/* The wait options of FreeBSD. */
#define FBSD_WNOHANG		1
#define FBSD_WUNTRACED		2
#define FBSD_WCONTINUED		4
#define FBSD_WNOWAIT		8
#define FBSD_WEXITED		16

/* wait4(int pid, int *status, int options, struct rusage *rusage). The
 * status and struct rusage have the same layout.
 */
int
sys_wait4(struct shim_frame *f)
{
	int *status = (int *) f->rsi;
	int fo = (int) f->rdx, o = 0, r;
	message m;

	if (fo & ~(FBSD_WNOHANG | FBSD_WUNTRACED | FBSD_WCONTINUED |
	    FBSD_WNOWAIT | FBSD_WEXITED))
		return FBSD_EINVAL;
	if (fo & FBSD_WNOHANG)
		o |= WNOHANG;
	if (fo & FBSD_WUNTRACED)
		o |= WUNTRACED;
	if (fo & FBSD_WCONTINUED)
		o |= WCONTINUED;
	if (fo & FBSD_WNOWAIT)
		o |= WNOWAIT;
	memset(&m, 0, sizeof(m));
	m.m_lc_pm_wait4.pid = (pid_t) f->rdi;
	m.m_lc_pm_wait4.options = o;
	m.m_lc_pm_wait4.addr = (vir_bytes) f->r10;
	if ((r = shim_call(PM_PROC_NR, PM_WAIT4, &m, &f->result)) != 0)
		return r;
	if (status != NULL)
		*status = m.m_pm_lc_wait4.status;
	return 0;
}

/* setsid(void) */
int
sys_setsid(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	return shim_call(PM_PROC_NR, PM_SETSID, &m, &f->result);
}

/* setpgid(pid_t pid, pid_t pgid) */
int
sys_setpgid(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_setpgid.pid = (pid_t) f->rdi;
	m.m_lc_pm_setpgid.pgid = (pid_t) f->rsi;
	return shim_call(PM_PROC_NR, PM_SETPGID, &m, &f->result);
}

/* getpgrp(void) */
int
sys_getpgrp(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	return shim_call(PM_PROC_NR, PM_GETPGRP, &m, &f->result);
}

/* getgroups(u_int gidsetsize, gid_t *gidset) */
int
sys_getgroups(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_groups.num = (int) f->rdi;
	m.m_lc_pm_groups.ptr = (vir_bytes) f->rsi;
	return shim_call(PM_PROC_NR, PM_GETGROUPS, &m, &f->result);
}

/* Process descriptors (pdfork, pdkill, pdgetpid). MINIX-CS has no process
 * descriptor in VFS: a process descriptor is a descriptor of /dev/null,
 * and the shim keeps its process ID in a table of the process. The table
 * goes to a child of fork with the descriptors.
 *
 * Differences from FreeBSD: a process that gets the descriptor from a
 * different process (SCM_RIGHTS) cannot use it with pdkill or pdgetpid.
 * The close of the descriptor does not end the process, because the shim
 * cannot know if it is the last reference: Casper sends the descriptor to
 * a different process and closes it. The child is a usual child: it sends
 * SIGCHLD and stays a zombie until its parent reaps it or ends.
 */
#define FBSD_PD_DAEMON		0x01
#define FBSD_PD_CLOEXEC		0x02
#define FBSD_PD_NOWAITPID	0x04
#define FBSD_O_CLOEXEC		0x00100000
#define NPROCDESC		64

static struct procdesc {
	int fd;			/* -1: free */
	pid_t pid;
} procdescs[NPROCDESC];
static int procdescs_ready;

static struct procdesc *
procdesc_find(int fd)
{
	int i;

	if (!procdescs_ready) {
		for (i = 0; i < NPROCDESC; i++)
			procdescs[i].fd = -1;
		procdescs_ready = 1;
	}
	for (i = 0; i < NPROCDESC; i++)
		if (procdescs[i].fd == fd)
			return &procdescs[i];
	return NULL;
}

/* pdfork(int *fdp, int flags) */
int
sys_pdfork(struct shim_frame *f)
{
	int *fdp = (int *) f->rdi;
	struct procdesc *pd;
	struct shim_frame of;
	message m;
	int fd, r;

	if (f->rsi & ~(uint64_t) (FBSD_PD_DAEMON | FBSD_PD_CLOEXEC |
	    FBSD_PD_NOWAITPID))
		return FBSD_EINVAL;
	if ((pd = procdesc_find(-1)) == NULL)
		return 23;			/* ENFILE */
	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) "/dev/null";
	of.rsi = (f->rsi & FBSD_PD_CLOEXEC) ? FBSD_O_CLOEXEC : 0;
	if ((r = sys_open(&of)) != 0)
		return r;
	fd = (int) of.result;
	memset(&m, 0, sizeof(m));
	if ((r = shim_call(PM_PROC_NR, PM_FORK, &m, &f->result)) != 0 ||
	    f->result == 0) {
		/* An error, or the child: it does not have the descriptor. */
		of.rdi = (uint64_t) fd;
		(void) sys_close(&of);
		return r;
	}
	pd->fd = fd;
	pd->pid = (pid_t) f->result;
	*fdp = fd;
	return 0;
}

/* pdgetpid(int fd, pid_t *pidp) */
int
sys_pdgetpid(struct shim_frame *f)
{
	struct procdesc *pd;

	if (f->rdi > INT_MAX || (pd = procdesc_find((int) f->rdi)) == NULL)
		return FBSD_EBADF;
	*(pid_t *) f->rsi = pd->pid;
	f->result = 0;
	return 0;
}

/* pdkill(int fd, int signum) */
int
sys_pdkill(struct shim_frame *f)
{
	struct procdesc *pd;

	if (f->rdi > INT_MAX || (pd = procdesc_find((int) f->rdi)) == NULL)
		return FBSD_EBADF;
	f->rdi = (uint64_t) pd->pid;
	return sys_kill(f);
}

/* Called before the close of 'fd': forget a process descriptor. */
void
shim_procdesc_close(int fd)
{
	struct procdesc *pd;

	if (fd >= 0 && (pd = procdesc_find(fd)) != NULL)
		pd->fd = -1;
}

/* wait6(idtype_t idtype, id_t id, int *status, int options,
 * struct __wrusage *wrusage, siginfo_t *info), with wait4. P_PID, P_PGID
 * and P_ALL are possible. The usage is 0.
 */
#define FBSD_P_PID		0
#define FBSD_P_PGID		2
#define FBSD_P_ALL		7
#define FBSD_WSTOPPED		FBSD_WUNTRACED
#define FBSD_WTRAPPED		32
#define FBSD_CLD_EXITED		1
#define FBSD_CLD_KILLED		2
#define FBSD_CLD_DUMPED		3
#define FBSD_CLD_STOPPED	5
#define FBSD_CLD_CONTINUED	6
#define FBSD_SIGCHLD		20
#define WRUSAGE_SIZE		(2 * 144)
#define SIGINFO_SIZE		80

int
sys_wait6(struct shim_frame *f)
{
	struct shim_frame wf;
	int32_t *info = (int32_t *) f->r9;
	int status = 0, r;
	int64_t id = (int64_t) f->rsi;

	memset(&wf, 0, sizeof(wf));
	switch (f->rdi) {
	case FBSD_P_PID:
		if (id <= 0)
			return FBSD_EINVAL;
		wf.rdi = (uint64_t) id;
		break;
	case FBSD_P_PGID:
		wf.rdi = (uint64_t) (id == 0 ? 0 : -id);
		break;
	case FBSD_P_ALL:
		wf.rdi = (uint64_t) -1;
		break;
	default:
		return FBSD_EINVAL;
	}
	if (!(f->r10 & (FBSD_WEXITED | FBSD_WSTOPPED | FBSD_WCONTINUED)))
		return FBSD_EINVAL;
	wf.rsi = (uint64_t) &status;
	wf.rdx = f->r10 & ~(uint64_t) (FBSD_WEXITED | FBSD_WTRAPPED);
	if ((r = sys_wait4(&wf)) != 0)
		return r;
	if (f->rdx != 0)
		*(int *) f->rdx = status;
	if (f->r8 != 0)
		memset((void *) f->r8, 0, WRUSAGE_SIZE);
	if (info != NULL) {
		memset(info, 0, SIGINFO_SIZE);
		if (wf.result != 0) {
			info[0] = FBSD_SIGCHLD;		/* si_signo */
			info[3] = (int32_t) wf.result;	/* si_pid */
			if (WIFEXITED(status)) {
				info[2] = FBSD_CLD_EXITED;
				info[5] = WEXITSTATUS(status);
			} else if (WIFSIGNALED(status)) {
				info[2] = WCOREDUMP(status) ? FBSD_CLD_DUMPED :
				    FBSD_CLD_KILLED;
				info[5] = WTERMSIG(status);
			} else if (WIFSTOPPED(status)) {
				info[2] = FBSD_CLD_STOPPED;
				info[5] = WSTOPSIG(status);
			} else {
				info[2] = FBSD_CLD_CONTINUED;
				info[5] = FBSD_SIGCHLD;
			}
		}
	}
	f->result = wf.result;
	return 0;
}
