/*
 * The process list of the FreeBSD shim: the sysctl kern.proc nodes, which
 * kvm_getprocs(3), ps(1) and the process functions of Qt and LXQt use.
 *
 * The MIB service of MINIX gives a list of struct kinfo_proc2 (NetBSD)
 * with kern.proc2. The shim asks for the list in the buffer of the caller,
 * with one entry for each struct kinfo_proc of FreeBSD (1088 bytes), and
 * then makes each entry a struct kinfo_proc.
 */
#include "shim.h"

#include <sys/exec.h>
#include <sys/exec_elf.h>
#include <sys/sysctl.h>
#include <minix/com.h>
#include <limits.h>

/* struct kinfo_proc of FreeBSD 15 on amd64: offsets of the fields */
#define KP_SIZE		1088
#define KP_STRUCTSIZE	0
#define KP_LAYOUT	4
#define KP_WCHAN	64
#define KP_PID		72
#define KP_PPID		76
#define KP_PGID		80
#define KP_TPGID	84
#define KP_SID		88
#define KP_TSID		92
#define KP_TDEV11	100
#define KP_SIGLIST	104
#define KP_SIGMASK	120
#define KP_SIGIGNORE	136
#define KP_SIGCATCH	152
#define KP_UID		168
#define KP_RUID		172
#define KP_SVUID	176
#define KP_RGID		180
#define KP_SVGID	184
#define KP_NGROUPS	188
#define KP_GROUPS	192
#define KP_SIZE_VM	256
#define KP_RSSIZE	264
#define KP_TSIZE	280
#define KP_DSIZE	288
#define KP_SSIZE	296
#define KP_PCTCPU	308
#define KP_ESTCPU	312
#define KP_SLPTIME	316
#define KP_SWTIME	320
#define KP_RUNTIME	328
#define KP_START	336
#define KP_FLAG		368
#define KP_KIFLAG	376
#define KP_STAT		388
#define KP_NICE		389
#define KP_WMESG	411
#define KP_LOGIN	420
#define KP_COMM		447
#define KP_TDEV		560
#define KP_ONCPU	568
#define KP_LASTCPU	572
#define KP_NUMTHREADS	596
#define KP_TID		600
#define KP_PRI		604
#define KP_RUSAGE	608

#define FBSD_KI_NGROUPS		16
#define FBSD_KI_WMESGLEN	9
#define FBSD_KI_LOGINLEN	18
#define FBSD_KI_COMMLEN		20
#define FBSD_P_CONTROLT		0x00000002
#define FBSD_P_SUGID		0x00000100
#define FBSD_P_SYSTEM		0x00000200
#define FBSD_P_TRACED		0x00000800
#define FBSD_P_INMEM		0x10000000
#define FBSD_KI_CTTY		1
#define FBSD_KI_SLEADER		2
#define FBSD_NODEV		((uint64_t) -1)

/* The FreeBSD KERN_PROC_* requests */
#define FBSD_KERN_PROC_ALL	0
#define FBSD_KERN_PROC_PID	1
#define FBSD_KERN_PROC_PGRP	2
#define FBSD_KERN_PROC_SESSION	3
#define FBSD_KERN_PROC_TTY	4
#define FBSD_KERN_PROC_UID	5
#define FBSD_KERN_PROC_RUID	6
#define FBSD_KERN_PROC_ARGS	7
#define FBSD_KERN_PROC_PROC	8
#define FBSD_KERN_PROC_RGID	10
#define FBSD_KERN_PROC_GID	11
#define FBSD_KERN_PROC_PATHNAME	12

#define FBSD_AT_EXECPATH	15	/* the path of the program */
#define FBSD_KERN_PROC_INC_THREAD 0x10

#define PUT(e, off, type, val)	do { type v_ = (type) (val);		\
	memcpy((char *) (e) + (off), &v_, sizeof(v_)); } while (0)

static void
put_str(char *e, size_t off, size_t size, const char *s, size_t max)
{
	size_t len;

	for (len = 0; len < max && len + 1 < size && s[len] != '\0'; len++)
		;
	memcpy(e + off, s, len);
	e[off + len] = '\0';
}

/* Make the kinfo_proc2 'p' a FreeBSD kinfo_proc at 'e'. */
static void
convert(char *e, const struct kinfo_proc2 *p)
{
	uint64_t flag = 0, kiflag = 0, rt;
	int i, n;

	memset(e, 0, KP_SIZE);
	PUT(e, KP_STRUCTSIZE, int32_t, KP_SIZE);
	PUT(e, KP_LAYOUT, int32_t, 1);	/* KI_LAYOUT */
	PUT(e, KP_WCHAN, uint64_t, p->p_wchan);
	PUT(e, KP_PID, int32_t, p->p_pid);
	PUT(e, KP_PPID, int32_t, p->p_ppid);
	PUT(e, KP_PGID, int32_t, p->p__pgid);
	PUT(e, KP_TPGID, int32_t, p->p_tpgid);
	PUT(e, KP_SID, int32_t, p->p_sid);
	PUT(e, KP_TSID, int32_t, (p->p_eflag & EPROC_CTTY) ? p->p_sid : 0);
	/* NO_DEV of MINIX is 0, NODEV of FreeBSD is all ones. */
	PUT(e, KP_TDEV11, uint32_t, p->p_tdev == 0 ? (uint32_t) FBSD_NODEV :
	    p->p_tdev);
	memcpy(e + KP_SIGLIST, &p->p_siglist, 16);
	memcpy(e + KP_SIGMASK, &p->p_sigmask, 16);
	memcpy(e + KP_SIGIGNORE, &p->p_sigignore, 16);
	memcpy(e + KP_SIGCATCH, &p->p_sigcatch, 16);
	PUT(e, KP_UID, uint32_t, p->p_uid);
	PUT(e, KP_RUID, uint32_t, p->p_ruid);
	PUT(e, KP_SVUID, uint32_t, p->p_svuid);
	PUT(e, KP_RGID, uint32_t, p->p_rgid);
	PUT(e, KP_SVGID, uint32_t, p->p_svgid);
	n = p->p_ngroups < FBSD_KI_NGROUPS ? p->p_ngroups : FBSD_KI_NGROUPS;
	if (n < 1) {
		/* The first group of FreeBSD is the effective group. */
		n = 1;
		PUT(e, KP_GROUPS, uint32_t, p->p_gid);
	} else
		for (i = 0; i < n; i++)
			PUT(e, KP_GROUPS + 4 * i, uint32_t, p->p_groups[i]);
	PUT(e, KP_NGROUPS, int16_t, n);
	PUT(e, KP_SIZE_VM, uint64_t, (uint64_t) p->p_vm_vsize * 4096);
	PUT(e, KP_RSSIZE, int64_t, p->p_vm_rssize);
	PUT(e, KP_TSIZE, int64_t, p->p_vm_tsize);
	PUT(e, KP_DSIZE, int64_t, p->p_vm_dsize);
	PUT(e, KP_SSIZE, int64_t, p->p_vm_ssize);
	PUT(e, KP_PCTCPU, uint32_t, p->p_pctcpu);
	PUT(e, KP_ESTCPU, uint32_t, p->p_estcpu);
	PUT(e, KP_SLPTIME, uint32_t, p->p_slptime);
	PUT(e, KP_SWTIME, uint32_t, p->p_swtime);
	rt = (uint64_t) p->p_rtime_sec * 1000000 + p->p_rtime_usec;
	PUT(e, KP_RUNTIME, uint64_t, rt);
	PUT(e, KP_START, int64_t, p->p_ustart_sec);
	PUT(e, KP_START + 8, int64_t, p->p_ustart_usec);
	if (p->p_realflag & P_CONTROLT)
		flag |= FBSD_P_CONTROLT;
	if (p->p_realflag & P_SUGID)
		flag |= FBSD_P_SUGID;
	if (p->p_realflag & P_SYSTEM)
		flag |= FBSD_P_SYSTEM;
	if (p->p_realflag & P_TRACED)
		flag |= FBSD_P_TRACED;
	if (p->p_realflag & P_INMEM)
		flag |= FBSD_P_INMEM;
	PUT(e, KP_FLAG, int64_t, flag);
	if (p->p_eflag & EPROC_CTTY)
		kiflag |= FBSD_KI_CTTY;
	if (p->p_eflag & EPROC_SLEADER)
		kiflag |= FBSD_KI_SLEADER;
	PUT(e, KP_KIFLAG, int64_t, kiflag);
	/* LSIDL to LSZOMB have the values of SIDL to SZOMB of FreeBSD. */
	PUT(e, KP_STAT, int8_t, p->p_stat);
	PUT(e, KP_NICE, int8_t, (int) p->p_nice - NZERO);
	put_str(e, KP_WMESG, FBSD_KI_WMESGLEN, p->p_wmesg,
	    sizeof(p->p_wmesg));
	put_str(e, KP_LOGIN, FBSD_KI_LOGINLEN, p->p_login,
	    sizeof(p->p_login));
	put_str(e, KP_COMM, FBSD_KI_COMMLEN, p->p_comm, sizeof(p->p_comm));
	PUT(e, KP_TDEV, uint64_t, p->p_tdev == 0 ? FBSD_NODEV : p->p_tdev);
	PUT(e, KP_ONCPU, int32_t, -1);	/* NOCPU */
	PUT(e, KP_LASTCPU, int32_t, p->p_cpuid);
	PUT(e, KP_NUMTHREADS, int32_t, p->p_nlwps > 0 ? p->p_nlwps : 1);
	PUT(e, KP_TID, int32_t, p->p_pid);
	/* struct priority: class, level, native level, user level */
	e[KP_PRI + 1] = (char) p->p_priority;
	e[KP_PRI + 3] = (char) p->p_usrpri;
	/* struct rusage: ru_utime, ru_stime, ru_maxrss, ..., ru_minflt,
	 * ru_majflt
	 */
	PUT(e, KP_RUSAGE + 0, int64_t, p->p_uutime_sec);
	PUT(e, KP_RUSAGE + 8, int64_t, p->p_uutime_usec);
	PUT(e, KP_RUSAGE + 16, int64_t, p->p_ustime_sec);
	PUT(e, KP_RUSAGE + 24, int64_t, p->p_ustime_usec);
	PUT(e, KP_RUSAGE + 32, int64_t, p->p_uru_maxrss);
	PUT(e, KP_RUSAGE + 64, int64_t, p->p_uru_minflt);
	PUT(e, KP_RUSAGE + 72, int64_t, p->p_uru_majflt);
}

/* The path of the file of the program for kern.proc.pathname: absolute,
 * without FBSD_ROOT and without a link in its last component, as
 * vn_fullpath() of FreeBSD gives it. Empty until exec_path_find() runs.
 */
static char exec_path[PATH_MAX];
static int exec_path_done;

/* VFS gives the path of the program in the aux vector (AT_EXECPATH) as a
 * path of MINIX, relative if the program was started with a relative
 * path. struct ps_strings at the top of the stack points to the
 * environment, and the aux vector follows it.
 */
static const char *
aux_exec_path(void)
{
	const struct ps_strings *psp;
	const AuxInfo *aux;

	psp = (const struct ps_strings *)
	    (shim_kerninfo()->kuserinfo->kui_user_sp - sizeof(*psp));
	aux = (const AuxInfo *) (psp->ps_envstr + psp->ps_nenvstr + 1);
	for (; aux->a_type != AT_NULL; aux++)
		if (aux->a_type == FBSD_AT_EXECPATH)
			return (const char *) aux->a_v;
	return NULL;
}

/* Fill exec_path from AT_EXECPATH. Return 0, or a FreeBSD error. */
static int
exec_path_find(void)
{
	struct shim_frame f;
	char path[PATH_MAX];
	const char *aux, *p;
	size_t rlen = sizeof(FBSD_ROOT) - 1, len;
	int r;

	exec_path_done = 1;
	if ((aux = aux_exec_path()) == NULL || strlen(aux) + 1 > sizeof(path))
		return FBSD_ENOENT;
	memcpy(path, aux, strlen(aux) + 1);
	if ((r = compat_follow(path, sizeof(path))) != 0)
		return r;
	p = path;
	if (strncmp(p, FBSD_ROOT, rlen) == 0 && p[rlen] == '/')
		p += rlen;
	len = 0;
	if (p[0] != '/') {
		memset(&f, 0, sizeof(f));
		f.rdi = (uint64_t) exec_path;
		f.rsi = sizeof(exec_path);
		if ((r = sys___getcwd(&f)) != 0)
			return r;
		len = strlen(exec_path);
		while (p[0] == '.' && p[1] == '/')
			p += 2;
		if (len > 1)
			exec_path[len++] = '/';
	}
	if (len + strlen(p) + 1 > sizeof(exec_path)) {
		exec_path[0] = '\0';
		return FBSD_ENAMETOOLONG;
	}
	memcpy(exec_path + len, p, strlen(p) + 1);
	return 0;
}

/* Called at the first system call of a program. A relative path depends on
 * the working directory, which the program can change: find the path now.
 */
void
shim_exec_path_init(void)
{
	const char *aux;

	if (exec_path_done)
		return;
	if ((aux = aux_exec_path()) == NULL || aux[0] != '/')
		(void) exec_path_find();
	else
		exec_path_done = -1;
}

/* kern.proc.pathname.<pid>, for the calling process only. */
static int
proc_pathname(int pid, void *oldp, size_t *oldlenp)
{
	struct shim_frame f;
	int r;

	memset(&f, 0, sizeof(f));
	if (pid != -1 && (sys_getpid(&f) != 0 || (uint64_t) pid != f.result))
		return FBSD_ESRCH;
	if (exec_path_done <= 0 && (r = exec_path_find()) != 0)
		return r;
	if (exec_path[0] == '\0')
		return FBSD_ENOENT;
	return sysctl_copy_out(exec_path, strlen(exec_path) + 1, oldp,
	    oldlenp);
}

/* kern.proc.<req>.<arg>: { 1, 14, req, arg }, or { 1, 14, req } for
 * KERN_PROC_ALL and KERN_PROC_PROC.
 */
int
shim_kern_proc(const int *name, unsigned int namelen, void *oldp,
	size_t *oldlenp)
{
	struct kinfo_proc2 kp2;
	int mib[6], req, r;
	size_t len, i, n;

	req = name[2] & ~FBSD_KERN_PROC_INC_THREAD;
	if (req == FBSD_KERN_PROC_PATHNAME)
		return namelen == 4 ? proc_pathname(name[3], oldp, oldlenp) :
		    FBSD_EINVAL;
	if (req == FBSD_KERN_PROC_ARGS) {
		if (namelen != 4)
			return FBSD_EINVAL;
		mib[0] = CTL_KERN;
		mib[1] = KERN_PROC_ARGS;
		mib[2] = name[3];
		mib[3] = KERN_PROC_ARGV;
		return shim_mib_sysctl(mib, 4, oldp, oldlenp, NULL, 0);
	}
	switch (req) {
	case FBSD_KERN_PROC_ALL:
	case FBSD_KERN_PROC_PROC:
		if (namelen != 3)
			return FBSD_EINVAL;
		mib[2] = KERN_PROC_ALL;
		mib[3] = 0;
		break;
	case FBSD_KERN_PROC_PID:	mib[2] = KERN_PROC_PID; break;
	case FBSD_KERN_PROC_PGRP:	mib[2] = KERN_PROC_PGRP; break;
	case FBSD_KERN_PROC_SESSION:	mib[2] = KERN_PROC_SESSION; break;
	case FBSD_KERN_PROC_TTY:	mib[2] = KERN_PROC_TTY; break;
	case FBSD_KERN_PROC_UID:	mib[2] = KERN_PROC_UID; break;
	case FBSD_KERN_PROC_RUID:	mib[2] = KERN_PROC_RUID; break;
	case FBSD_KERN_PROC_GID:	mib[2] = KERN_PROC_GID; break;
	case FBSD_KERN_PROC_RGID:	mib[2] = KERN_PROC_RGID; break;
	default:
		return FBSD_ENOENT;
	}
	if (req != FBSD_KERN_PROC_ALL && req != FBSD_KERN_PROC_PROC) {
		if (namelen != 4)
			return FBSD_EINVAL;
		mib[3] = name[3];
	}
	mib[0] = CTL_KERN;
	mib[1] = KERN_PROC2;
	mib[4] = KP_SIZE;
	len = oldp != NULL ? *oldlenp : 0;
	mib[5] = (int) (len / KP_SIZE);
	r = shim_mib_sysctl(mib, 6, oldp, &len, NULL, 0);
	if (r != 0 && r != FBSD_ENOMEM)
		return r;
	*oldlenp = len;
	if (oldp == NULL)
		return 0;
	n = len / KP_SIZE;
	if (n > (size_t) mib[5])
		n = (size_t) mib[5];
	for (i = 0; i < n; i++) {
		memcpy(&kp2, (char *) oldp + i * KP_SIZE, sizeof(kp2));
		convert((char *) oldp + i * KP_SIZE, &kp2);
	}
	if (r == 0 && req == FBSD_KERN_PROC_PID && n == 0)
		return FBSD_ESRCH;
	return r;
}
