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

/* fork(void) */
int
sys_fork(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	return shim_call(PM_PROC_NR, PM_FORK, &m, &f->result);
}

/* The frame of a new program, as minix_stack_fill() of the MINIX libc
 * makes it: argc, argv, envp, room for the aux vector and the name of the
 * program, the strings, and struct ps_strings at the top.
 */
#define FRAME_MIN	(sizeof(char *) + 2 * sizeof(void *) + \
	sizeof(AuxInfo) * PMEF_AUXVECTORS + PMEF_EXECNAMELEN1 + \
	sizeof(struct ps_strings))

static size_t
str_len(const char *s)
{
	size_t n = 0;

	while (s[n] != '\0')
		n++;
	return n;
}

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
		size += sizeof(char *) + str_len(argv[i]) + 1;
	for (i = 0; envp != NULL && envp[i] != NULL; i++, envc++)
		size += sizeof(char *) + str_len(envp[i]) + 1;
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
		n = str_len(argv[i]) + 1;
		*fpw++ = (char *) (vsp + (fp - frame));
		memcpy(fp, argv[i], n);
		fp += n;
	}
	*fpw++ = NULL;
	for (i = 0; i < envc; i++) {
		n = str_len(envp[i]) + 1;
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
	plen = str_len(path);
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
