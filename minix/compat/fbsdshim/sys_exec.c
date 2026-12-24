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

/* The top of the stack of the shim in the child of posix_spawn(3), or 0.
 * The child runs on a stack of some kilobytes that the program gives (one
 * page on FreeBSD), and the calls of the shim, for example execve with
 * a path in /compat/freebsd, need more. entry.S uses this stack if it is
 * set. The child does not return from execve, or it exits.
 */
#define SPAWN_STACK_SIZE	(64 * 1024)
vir_bytes shim_spawn_stack;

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
	struct shim_frame mf;
	int r;

	if (flags != FBSD_RFSPAWN && (flags & ~(uint64_t) FBSD_RFNOWAIT) !=
	    (FBSD_RFPROC | FBSD_RFFDG))
		return FBSD_EINVAL;
	if ((r = sys_fork(f)) != 0 || f->result != 0 || flags != FBSD_RFSPAWN)
		return r;

	/* The child of posix_spawn. */
	memset(&mf, 0, sizeof(mf));
	mf.rsi = SPAWN_STACK_SIZE;
	mf.rdx = PROT_READ | PROT_WRITE;
	mf.r10 = 0x1000 | 0x0002;		/* MAP_ANON | MAP_PRIVATE */
	mf.r8 = (uint64_t) -1;
	if (sys_mmap(&mf) == 0)
		shim_spawn_stack = (vir_bytes) mf.result + SPAWN_STACK_SIZE;
	f->result = 0;
	return 0;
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

/* Start the program 'path' with PM_EXEC. A program with an absolute path
 * in FBSD_ROOT runs before the program of MINIX with that path.
 */
static int
exec_program(const char *path, char *const *argv, char *const *envp)
{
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
		if ((r == FBSD_ENOENT || r == FBSD_ENOTDIR) &&
		    compat_resolve(cpath, sizeof(cpath), 1)) {
			m.m_lc_pm_exec.namelen = strlen(cpath) + 1;
			r = shim_call(PM_PROC_NR, PM_EXEC, &m, &res);
		}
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

/* The longest first line of a script that the shim reads, and the most
 * words after the interpreter.
 */
#define SCRIPT_LINE	1024
#define SCRIPT_WORDS	8
#define SCRIPT_DEPTH	4

/* Read at most 'size' bytes of the start of file 'path' into 'buf'.
 * Return the number of bytes, or a FreeBSD errno value below 0.
 */
static ssize_t
read_start(const char *path, char *buf, size_t size)
{
	struct shim_frame of;
	ssize_t got;
	int fd, r;

	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) path;
	of.rsi = FBSD_O_CLOEXEC;		/* O_RDONLY */
	if ((r = sys_open(&of)) != 0)
		return -r;
	fd = (int) of.result;
	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) fd;
	of.rsi = (uint64_t) buf;
	of.rdx = size;
	r = sys_read(&of);
	got = r == 0 ? (ssize_t) of.result : 0;
	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) fd;
	(void) sys_close(&of);
	return got;
}

/* If 'path' is a script ("#!" at the start), split its first line into
 * 'words' (the interpreter first) in 'line'. Return the number of words,
 * 0 if it is not a script, or a FreeBSD errno value below 0.
 */
static int
script_words(const char *path, char *line, char **words)
{
	ssize_t got;
	char *p;
	int n = 0;

	if ((got = read_start(path, line, SCRIPT_LINE - 1)) < 0)
		return (int) got;
	if (got < 2 || line[0] != '#' || line[1] != '!')
		return 0;
	line[got] = '\0';
	for (p = line + 2; *p != '\0' && *p != '\n'; ) {
		while (*p == ' ' || *p == '\t')
			*p++ = '\0';
		if (*p == '\0' || *p == '\n')
			break;
		if (n == SCRIPT_WORDS + 1)
			return -FBSD_ENOEXEC;
		words[n++] = p;
		while (*p != '\0' && *p != '\n' && *p != ' ' && *p != '\t')
			p++;
	}
	*p = '\0';
	return n > 0 ? n : -FBSD_ENOEXEC;
}

/* execve(const char *fname, char **argv, char **envv). The shim runs the
 * interpreter of a script itself, with the lookup in FBSD_ROOT first: VFS
 * would find the interpreter in the MINIX root only, for example the
 * MINIX /bin/sh for a FreeBSD shell script. As on FreeBSD, the
 * interpreter gets the words of the first line, the path of the script,
 * and the arguments after argv[0].
 *
 * The child of posix_spawn(3) (rfork with RFSPAWN) calls execve on a small
 * stack: the lines and the argument lists of a script are in memory of
 * mmap, not on the stack.
 */
int
sys_execve(struct shim_frame *f)
{
	const char *path = (const char *) f->rdi;
	char *const *argv = (char *const *) f->rsi;
	char *const *envp = (char *const *) f->rdx;
	char start[2], *words[SCRIPT_WORDS + 1], *lines, **nargv;
	struct shim_frame mf;
	size_t argc, max, size;
	ssize_t got;
	int depth, n, i, r;

	if ((got = read_start(path, start, sizeof(start))) < 0)
		return (int) -got;
	if (got < 2 || start[0] != '#' || start[1] != '!')
		return exec_program(path, argv, envp);

	/* Each level of interpreter has a line and an argument list of at
	 * most 'max' entries.
	 */
	for (argc = 0; argv != NULL && argv[argc] != NULL; argc++)
		;
	max = SCRIPT_DEPTH * (SCRIPT_WORDS + 2) + argc + 1;
	size = SCRIPT_DEPTH * (SCRIPT_LINE + max * sizeof(char *));
	memset(&mf, 0, sizeof(mf));
	mf.rsi = size;
	mf.rdx = PROT_READ | PROT_WRITE;
	mf.r10 = 0x1000 | 0x0002;		/* MAP_ANON | MAP_PRIVATE */
	mf.r8 = (uint64_t) -1;
	if ((r = sys_mmap(&mf)) != 0)
		return r;
	nargv = (char **) mf.result;
	lines = (char *) (nargv + SCRIPT_DEPTH * max);

	for (depth = 0; ; depth++) {
		if ((n = script_words(path, lines + depth * SCRIPT_LINE,
		    words)) < 0) {
			r = -n;
			break;
		}
		if (n == 0) {
			r = exec_program(path, argv, envp);
			break;
		}
		if (depth == SCRIPT_DEPTH - 1) {
			r = FBSD_ELOOP;
			break;
		}
		for (argc = 0; argv != NULL && argv[argc] != NULL; argc++)
			;
		for (i = 0; i < n; i++)
			nargv[depth * max + i] = words[i];
		nargv[depth * max + n] = (char *) path;
		for (i = 1; i < (int) argc; i++)
			nargv[depth * max + n + i] = argv[i];
		nargv[depth * max + n + (argc > 0 ? argc : 1)] = NULL;
		argv = &nargv[depth * max];
		path = words[0];
	}

	memset(&mf, 0, sizeof(mf));
	mf.rdi = (uint64_t) nargv;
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
 * struct rusage has the same layout, and so has the status, except for a
 * child that continued: MINIX gives 0xffff, FreeBSD 0x13 (SIGCONT).
 */
#define FBSD_W_CONTINUED	0x13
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
		*status = WIFCONTINUED(m.m_pm_lc_wait4.status) ?
		    FBSD_W_CONTINUED : m.m_pm_lc_wait4.status;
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
	int n = (int) f->rdi;

	/* The NGROUPS_MAX of FreeBSD is larger: PM refuses a larger count. */
	if (n > NGROUPS_MAX)
		n = NGROUPS_MAX;
	memset(&m, 0, sizeof(m));
	m.m_lc_pm_groups.num = n;
	m.m_lc_pm_groups.ptr = (vir_bytes) f->rsi;
	return shim_call(PM_PROC_NR, PM_GETGROUPS, &m, &f->result);
}

/* Process descriptors (pdfork, pdkill, pdgetpid). MINIX-CS has no process
 * descriptor in VFS: a process descriptor is a kqueue with an EVFILT_PROC
 * event for the exit of the child, so that poll(2) and select(2) give it
 * as readable when the child has exited (Qt waits for its children so).
 * The shim keeps the process ID in a table of the process. The table goes
 * to a child of fork; the kqueue does not.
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
	struct shim_frame of, kf;
	message m;
	int fd, r;

	if (f->rsi & ~(uint64_t) (FBSD_PD_DAEMON | FBSD_PD_CLOEXEC |
	    FBSD_PD_NOWAITPID))
		return FBSD_EINVAL;
	if ((pd = procdesc_find(-1)) == NULL)
		return 23;			/* ENFILE */
	/* The kqueue first: the child does not get it. */
	memset(&of, 0, sizeof(of));
	of.rdi = (f->rsi & FBSD_PD_CLOEXEC) ? FBSD_KQUEUE_CLOEXEC : 0;
	if ((r = sys_kqueuex(&of)) != 0)
		return r;
	fd = (int) of.result;
	memset(&m, 0, sizeof(m));
	if ((r = shim_call(PM_PROC_NR, PM_FORK, &m, &f->result)) == 0 &&
	    f->result == 0)
		return 0;	/* the child */
	if (r == 0 && (r = shim_procdesc_watch(fd, (pid_t) f->result)) != 0) {
		/* The caller cannot know the child: stop it. */
		memset(&kf, 0, sizeof(kf));
		kf.rdi = f->result;
		kf.rsi = 9;			/* SIGKILL */
		(void) sys_kill(&kf);
	}
	if (r != 0) {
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
#define FBSD_SIGCONT		19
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
	if (!(f->r10 & (FBSD_WEXITED | FBSD_WSTOPPED | FBSD_WCONTINUED |
	    FBSD_WTRAPPED)))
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
			if (status == FBSD_W_CONTINUED) {
				info[2] = FBSD_CLD_CONTINUED;
				info[5] = FBSD_SIGCONT;
			} else if (WIFEXITED(status)) {
				info[2] = FBSD_CLD_EXITED;
				info[5] = WEXITSTATUS(status);
			} else if (WIFSIGNALED(status)) {
				info[2] = WCOREDUMP(status) ? FBSD_CLD_DUMPED :
				    FBSD_CLD_KILLED;
				info[5] = WTERMSIG(status);
			} else if (WIFSTOPPED(status)) {
				info[2] = FBSD_CLD_STOPPED;
				info[5] = WSTOPSIG(status);
			}
		}
	}
	f->result = wf.result;
	return 0;
}
