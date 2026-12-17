/*
 * The kernel interfaces that the DTrace framework uses, for the dtrace
 * driver. The driver runs as one MINIX process with one thread. Thus the
 * locks only record their state, and a cross call runs the function at once.
 */
#ifndef _DTRACE_MINIX_KERN_H_
#define _DTRACE_MINIX_KERN_H_

#include <sys/types.h>
#include <sys/queue.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Processes and threads. */
struct kdtrace_proc;
struct kdtrace_thread;
struct cpu_info;
struct kauth_cred;
typedef struct kauth_cred *kauth_cred_t;

struct proc {
	pid_t			p_pid;
	int			p_endpoint;	/* MINIX endpoint */
	struct proc		*p_pptr;
	char			p_comm[16];
	int			p_flag;
	kauth_cred_t		p_cred;
	struct kdtrace_proc	*p_dtrace;
};
typedef struct proc proc_t;

struct lwp {
	struct proc		*l_proc;
	kauth_cred_t		l_cred;
	lwpid_t			l_lid;
	int			l_stat;
	struct cpu_info		*l_cpu;
	struct kdtrace_thread	*l_dtrace;
};
typedef struct lwp lwp_t;

/* The process and the thread where the current probe fired. */
extern struct lwp *dtrace_minix_curlwp;
#define curlwp		(dtrace_minix_curlwp)
#define curproc		(curlwp->l_proc)
extern struct proc proc0;
extern struct lwp lwp0;

#define MAXCOMLEN	16
#define PRI_NONE	(-1)
#define LSONPROC	7

/* Processors. */
typedef unsigned long cpuid_t;
struct cpu_info {
	cpuid_t			ci_cpuid;
	int			ci_index;
};
/* MAXCPUS comes from <machine/param.h>. */
extern struct cpu_info dtrace_minix_cpus[MAXCPUS];
extern int ncpu;
extern int dtrace_minix_curcpu;
#define curcpu()		(&dtrace_minix_cpus[dtrace_minix_curcpu])
#define cpu_number()		(dtrace_minix_curcpu)
#define cpu_index(ci)		((ci)->ci_index)
#define cpu_lookup(i)		(&dtrace_minix_cpus[(i)])
typedef int CPU_INFO_ITERATOR;
/* As on NetBSD: used as "for (CPU_INFO_FOREACH(cii, ci))". */
#define CPU_INFO_FOREACH(cii, ci) \
	(cii) = 0, (ci) = &dtrace_minix_cpus[0]; (cii) < ncpu; \
	    (cii)++, (ci) = &dtrace_minix_cpus[(cii)]

/* Locks. */
typedef enum { MUTEX_DEFAULT, MUTEX_SPIN, MUTEX_ADAPTIVE } kmutex_type_t;
#define IPL_NONE	0
#define IPL_HIGH	7
typedef struct kmutex { int mtx_held; } kmutex_t;
extern kmutex_t cpu_lock;
/* A function: sys/mutex.h of the framework maps its mutex_init() to it. */
void	mutex_init(kmutex_t *, kmutex_type_t, int);
#define mutex_destroy(m)	((void)(m))
#define mutex_enter(m)		((m)->mtx_held = 1)
#define mutex_exit(m)		((m)->mtx_held = 0)
#define mutex_tryenter(m)	((m)->mtx_held ? 0 : ((m)->mtx_held = 1))
#define mutex_owned(m)		((m)->mtx_held)
#define mutex_spin_enter(m)	mutex_enter(m)
#define mutex_spin_exit(m)	mutex_exit(m)

typedef enum { RW_READER, RW_WRITER } krw_t;
typedef struct krwlock { int rw_readers; int rw_writer; } krwlock_t;
#define rw_init(l)		((l)->rw_readers = (l)->rw_writer = 0)
#define rw_destroy(l)		((void)(l))
#define rw_enter(l, op)		((op) == RW_WRITER ? \
	(void)((l)->rw_writer = 1) : (void)((l)->rw_readers++))
#define rw_exit(l)		((l)->rw_writer ? (void)((l)->rw_writer = 0) : \
	(void)((l)->rw_readers--))
#define rw_read_held(l)		((l)->rw_readers > 0)
#define rw_write_held(l)	((l)->rw_writer)
#define rw_lock_held(l)		((l)->rw_writer || (l)->rw_readers > 0)
#define rw_iswriter(l)		((l)->rw_writer)

typedef struct kcondvar { int cv_unused; } kcondvar_t;
#define cv_init(c, n)		((void)(c))
#define cv_destroy(c)		((void)(c))
#define cv_signal(c)		((void)(c))
#define cv_broadcast(c)		((void)(c))
int	cv_wait(kcondvar_t *, kmutex_t *);
int	cv_timedwait(kcondvar_t *, kmutex_t *, int);

/* Memory. */
#define KM_SLEEP	0x0000
#define KM_NOSLEEP	0x0001
void	*kmem_alloc(size_t, int);
void	*kmem_zalloc(size_t, int);
void	kmem_free(void *, size_t);

typedef struct vmem vmem_t;
typedef uintptr_t vmem_addr_t;
typedef size_t vmem_size_t;
#define VM_SLEEP	0x0001
#define VM_NOSLEEP	0x0002
#define VM_BESTFIT	0x0010
#define VM_INSTANTFIT	0x0020
vmem_t	*vmem_create(const char *, vmem_addr_t, vmem_size_t, vmem_size_t,
	    void *, void *, vmem_t *, vmem_size_t, int, int);
void	vmem_destroy(vmem_t *);
int	vmem_alloc(vmem_t *, vmem_size_t, int, vmem_addr_t *);
void	vmem_free(vmem_t *, vmem_addr_t, vmem_size_t);
extern vmem_t *kmem_arena;

/*
 * The physical memory, in pages. The framework limits the size of the
 * buffers of each CPU with it. dtmx_init() gets the values from VM.
 */
extern long physmem;
extern long dtrace_minix_pagesize;
#define PAGE_SIZE	dtrace_minix_pagesize

/*
 * Files and vnodes. The framework keeps the state of an open of the device
 * in f_data. The driver makes one file for each open (a cloned minor).
 */
struct vnode {
	void			*v_op;
};
typedef void vnodeops_t;
typedef struct vnode vnode_t;
struct fileops;
struct file {
	void			*f_data;
	struct vnode		*f_vnode;
	const struct fileops	*f_ops;
	int			f_minor;
};
typedef struct file file_t;
struct stat;
struct fileops {
	int	(*fo_read)(struct file *, off_t *, void *, int);
	int	(*fo_write)(struct file *, off_t *, void *, int);
	int	(*fo_ioctl)(struct file *, u_long, void *);
	int	(*fo_fcntl)(struct file *, u_int, void *);
	int	(*fo_poll)(struct file *, int);
	int	(*fo_stat)(struct file *, struct stat *);
	int	(*fo_close)(struct file *);
	int	(*fo_kqfilter)(struct file *, void *);
};
#define fbadop_read	NULL
#define fbadop_write	NULL
#define fnullop_fcntl	NULL
#define fnullop_poll	NULL
#define fbadop_stat	NULL
#define fnullop_kqfilter NULL
int	fd_allocfile(struct file **, int *);
int	fd_clone(struct file *, int, int, const struct fileops *, void *);

/* The device switch: the driver calls d_open of dtrace_cdevsw. */
#define dev_type_open(n)	int n(dev_t, int, int, struct lwp *)
struct cdevsw {
	int	(*d_open)(dev_t, int, int, struct lwp *);
	void	*d_close, *d_read, *d_write, *d_ioctl, *d_stop, *d_tty,
		*d_poll, *d_mmap, *d_kqfilter, *d_discard;
	int	d_flag;
};
#define noclose		NULL
#define noread		NULL
#define nowrite		NULL
#define noioctl		NULL
#define nostop		NULL
#define notty		NULL
#define nopoll		NULL
#define nommap		NULL
#define nokqfilter	NULL
#define nodiscard	NULL
#define D_OTHER		0
#define D_MPSAFE	0

/* Signals from the raise() and stop() actions. */
extern kmutex_t *proc_lock;
void	dtrace_minix_psignal(struct proc *, int);
#define psignal(p, s)	dtrace_minix_psignal((p), (s))
struct vattr;
typedef struct vattr vattr_t;
typedef int vtype_t;

/* Credentials. */
struct kauth_cred {
	uid_t	cr_uid, cr_euid, cr_svuid;
	gid_t	cr_gid, cr_egid, cr_svgid;
};
#define kauth_cred_get()		(curproc->p_cred)
#define kauth_cred_getuid(c)		((c)->cr_uid)
#define kauth_cred_geteuid(c)		((c)->cr_euid)
#define kauth_cred_getsvuid(c)		((c)->cr_svuid)
#define kauth_cred_getgid(c)		((c)->cr_gid)
#define kauth_cred_getegid(c)		((c)->cr_egid)
#define kauth_cred_getsvgid(c)		((c)->cr_svgid)
#define kauth_cred_ngroups(c)		0
extern kauth_cred_t cred0;
void	kauth_cred_hold(kauth_cred_t);
void	kauth_cred_free(kauth_cred_t);
int	kauth_cred_getgroups(kauth_cred_t, gid_t *, size_t, int);
int	kauth_cred_ismember_gid(kauth_cred_t, gid_t, int *);

/* Time, interrupts and processors. */
extern int hz;
#define splhigh()		0
#define splx(s)			((void)(s))
#define kpreempt_disable()	do { } while (0)
#define kpreempt_enable()	do { } while (0)
int	kpause(const char *, bool, int, kmutex_t *);

/* Time in nanoseconds (hrtime_t): since boot, and since the epoch. */
long long dtrace_gethrtime(void);
long long dtrace_gethrestime(void);

typedef void (*xcfunc_t)(void *, void *);
uint64_t xc_broadcast(unsigned int, xcfunc_t, void *, void *);
uint64_t xc_unicast(unsigned int, xcfunc_t, void *, void *, struct cpu_info *);
#define xc_wait(w)		((void)(w))

/* Messages and failures. */
extern const char *panicstr;
void	panic(const char *, ...) __dead __printflike(1, 2);
void	vpanic(const char *, va_list) __dead;
void	uprintf(const char *, ...) __printflike(1, 2);
#define KASSERT(e)		do { if (!(e)) panic("assertion %s failed", #e); } while (0)
#define KDASSERT(e)		KASSERT(e)

/* Data transfer to and from the process that calls the driver. */
int	copyin(const void *, void *, size_t);
int	copyout(const void *, void *, size_t);
int	copyinstr(const void *, void *, size_t, size_t *);
int	copyin_pid(pid_t, const void *, void *, size_t);

/* The registers of a thread (not available: the records have none). */
struct trapframe;
struct trapframe *lwp_trapframe(struct lwp *);

/* Callouts (not used: the driver has no timers there). */
typedef struct callout { int c_unused; } callout_t;
#define callout_init(c, f)	((void)(c))
#define callout_destroy(c)	((void)(c))
#define callout_stop(c)		((void)(c))
#define callout_halt(c, l)	((void)(c))

/*
 * Random numbers, for the rand() function of D: not for cryptography. The
 * small C library of the system services has no arc4random(3).
 */
void	dtrace_minix_random(void *, size_t);
#define cprng_fast(p, s)	dtrace_minix_random((p), (s))

/* sysctl (the driver has no sysctl nodes). */
#define SYSCTL_SETUP(name, desc)	static void name(void)

/*
 * Modules. The kernel of MINIX is the module "netbsd" for the framework
 * (the name that the providers use for the base kernel). The driver has
 * no other modules.
 */
typedef enum { MODULE_SOURCE_KERNEL, MODULE_SOURCE_BOOT,
	MODULE_SOURCE_FILESYS } modsrc_t;
typedef enum { MODULE_CLASS_ANY, MODULE_CLASS_MISC } modclass_t;
typedef enum { MODULE_CMD_INIT, MODULE_CMD_FINI, MODULE_CMD_STAT,
	MODULE_CMD_AUTOUNLOAD } modcmd_t;
struct module {
	const char		*mod_name;
	modsrc_t		mod_source;
	TAILQ_ENTRY(module)	mod_chain;
};
typedef struct module module_t;
TAILQ_HEAD(modlist, module);
extern struct modlist module_list;
#define module_name(m)		((m)->mod_name)
#define module_source(m)	((m)->mod_source)
module_t *module_kernel(void);
int	module_autoload(const char *, modclass_t);
#define kernconfig_lock()	do { } while (0)
#define kernconfig_unlock()	do { } while (0)

#endif /* _DTRACE_MINIX_KERN_H_ */
