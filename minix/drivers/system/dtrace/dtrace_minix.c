/*
 * The MINIX part of the DTrace framework. dtrace.c includes this file at its
 * end, thus this file can use the static data of the framework.
 *
 * This file gives:
 * - the kernel interfaces that the framework uses (memory, processors,
 *   time, copies, messages);
 * - the "ipc" and "profile" providers, which get their events from the
 *   probe records of the kernel;
 * - the dtmx_ functions that the MINIX driver (mxdrv.c) calls.
 *
 * The driver is one process with one thread. A probe fires when the driver
 * reads its record from the kernel, not when the event occurs. The context
 * of the probe (process, CPU, time) comes from the record.
 */

#include "mxif.h"
#include <minix/dtrace.h>

/* The state of the processors, the processes and the time. */
struct cpu_info dtrace_minix_cpus[MAXCPUS];
int ncpu = 1;
int dtrace_minix_curcpu;
cpu_core_t cpu_core[MAXCPUS];
solaris_cpu_t solaris_cpu[MAXCPUS];
kmutex_t cpu_lock;
static kmutex_t dtrace_minix_proc_lock;
kmutex_t *proc_lock = &dtrace_minix_proc_lock;
int hz = 60;
long physmem;
long dtrace_minix_pagesize;
vmem_t *kmem_arena;
const char *panicstr;

static struct kauth_cred dtrace_minix_cred0;
kauth_cred_t cred0 = &dtrace_minix_cred0;
struct proc proc0 = { .p_pid = 0, .p_comm = "kernel" };
struct lwp lwp0 = { .l_proc = &proc0, .l_lid = 1 };
struct lwp *dtrace_minix_curlwp = &lwp0;

/* The process of the record that is in use as probe context. */
static struct kauth_cred dtrace_minix_rec_cred;
static struct proc dtrace_minix_rec_proc;
static struct lwp dtrace_minix_rec_lwp = {
	.l_proc = &dtrace_minix_rec_proc, .l_lid = 1
};

/* Time: the TSC of the probe record, or of now when there is no record. */
static uint64_t dtrace_minix_tsc_freq = 1;
static uint64_t dtrace_minix_rec_tsc;

/* The hooks of the kernel interface of the framework. */
dtrace_trap_func_t dtrace_trap_func;
dtrace_invop_func_t dtrace_invop_func;
dtrace_doubletrap_func_t dtrace_doubletrap_func;
int dtrace_vtime_active;
dtrace_vtime_switch_func_t dtrace_vtime_switch_func;
dtrace_fork_func_t dtrace_fasttrap_fork;
dtrace_execexit_func_t dtrace_fasttrap_exec;
dtrace_execexit_func_t dtrace_fasttrap_exit;
dtrace_cacheid_t dtrace_predcache_id;

/* The modules: only the kernel. */
static struct module dtrace_minix_kmod = {
	.mod_name = "netbsd", .mod_source = MODULE_SOURCE_KERNEL
};
struct modlist module_list = TAILQ_HEAD_INITIALIZER(module_list);

module_t *
module_kernel(void)
{
	return &dtrace_minix_kmod;
}

int
module_autoload(const char *name, modclass_t class)
{
	return ENOENT;
}

/*===========================================================================*
 *				Messages				     *
 *===========================================================================*/
void
vcmn_err(int level, const char *fmt, va_list ap)
{
	char buf[256];

	vsnprintf(buf, sizeof(buf), fmt, ap);
	mxdrv_log(buf);
}

void
cmn_err(int level, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vcmn_err(level, fmt, ap);
	va_end(ap);
}

void
uprintf(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vcmn_err(CE_NOTE, fmt, ap);
	va_end(ap);
}

void
vpanic(const char *fmt, va_list ap)
{
	panicstr = fmt;
	vcmn_err(CE_PANIC, fmt, ap);
	abort();
}

void
panic(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vpanic(fmt, ap);
	va_end(ap);
}

/*===========================================================================*
 *				Locks					     *
 *===========================================================================*/
/* The driver has one thread: a lock only records that it is held. */
void
(mutex_init)(kmutex_t *m, kmutex_type_t type, int ipl)
{
	m->mtx_held = 0;
}

int
kpause(const char *wmesg, bool intr, int timo, kmutex_t *mtx)
{
	return 0;
}

/*===========================================================================*
 *				Memory					     *
 *===========================================================================*/
void *
solaris_kmem_alloc(size_t size, int flags)
{
	return malloc(size > 0 ? size : 1);
}

void *
solaris_kmem_zalloc(size_t size, int flags)
{
	return calloc(1, size > 0 ? size : 1);
}

void
solaris_kmem_free(void *buf, size_t size)
{
	free(buf);
}

struct kmem_cache {
	size_t	kc_size;
};

kmem_cache_t *
kmem_cache_create(char *name, size_t size, size_t align,
    int (*ctor)(void *, void *, int), void (*dtor)(void *, void *),
    void (*reclaim)(void *), void *arg, vmem_t *vmp, int flags)
{
	kmem_cache_t *kc;

	if ((kc = malloc(sizeof(*kc))) == NULL)
		return NULL;
	kc->kc_size = size;
	return kc;
}

void
kmem_cache_destroy(kmem_cache_t *kc)
{
	free(kc);
}

void *
kmem_cache_alloc(kmem_cache_t *kc, int flags)
{
	return malloc(kc->kc_size);
}

void
kmem_cache_free(kmem_cache_t *kc, void *buf)
{
	free(buf);
}

/*
 * The framework uses an arena only for the probe identifiers: one unit at a
 * time, from 1 up. The arena gives freed units again first.
 */
struct vmem {
	vmem_addr_t	vm_next;	/* the next unit not given yet */
	vmem_addr_t	vm_end;		/* the end of the arena */
	vmem_addr_t	*vm_free;	/* the freed units */
	size_t		vm_nfree, vm_maxfree;
};

vmem_t *
vmem_create(const char *name, vmem_addr_t base, vmem_size_t size,
    vmem_size_t quantum, void *importfn, void *releasefn, vmem_t *source,
    vmem_size_t qcache_max, int flags, int ipl)
{
	vmem_t *vm;

	if ((vm = calloc(1, sizeof(*vm))) == NULL)
		return NULL;
	vm->vm_next = base;
	vm->vm_end = base + size;
	return vm;
}

void
vmem_destroy(vmem_t *vm)
{
	free(vm->vm_free);
	free(vm);
}

int
vmem_alloc(vmem_t *vm, vmem_size_t size, int flags, vmem_addr_t *addrp)
{
	KASSERT(size == 1);
	if (vm->vm_nfree > 0) {
		*addrp = vm->vm_free[--vm->vm_nfree];
		return 0;
	}
	if (vm->vm_next >= vm->vm_end)
		return ENOMEM;
	*addrp = vm->vm_next++;
	return 0;
}

void
vmem_free(vmem_t *vm, vmem_addr_t addr, vmem_size_t size)
{
	vmem_addr_t *nf;
	size_t n;

	KASSERT(size == 1);
	if (vm->vm_nfree == vm->vm_maxfree) {
		n = vm->vm_maxfree ? vm->vm_maxfree * 2 : 64;
		if ((nf = realloc(vm->vm_free, n * sizeof(*nf))) == NULL)
			return;		/* the unit is lost, not used again */
		vm->vm_free = nf;
		vm->vm_maxfree = n;
	}
	vm->vm_free[vm->vm_nfree++] = addr;
}

/*===========================================================================*
 *				Task queue				     *
 *===========================================================================*/
/*
 * The framework puts work on its task queue while it has its locks. The
 * driver runs the work after each request, when it has no locks.
 */
struct taskq {
	struct {
		task_func_t	*func;
		void		*arg;
	}	tq_ent[16];
	int	tq_n;
};
static struct taskq dtrace_minix_taskq;

taskq_t *
taskq_create(const char *name, int nthreads, pri_t pri, int minalloc,
    int maxalloc, uint_t flags)
{
	return &dtrace_minix_taskq;
}

taskqid_t
taskq_dispatch(taskq_t *tq, task_func_t func, void *arg, uint_t flags)
{
	int i;

	/* The same work two times is the same as one time. */
	for (i = 0; i < tq->tq_n; i++)
		if (tq->tq_ent[i].func == func && tq->tq_ent[i].arg == arg)
			return (taskqid_t)(i + 1);
	if (tq->tq_n == __arraycount(tq->tq_ent))
		return 0;
	tq->tq_ent[tq->tq_n].func = func;
	tq->tq_ent[tq->tq_n].arg = arg;
	return (taskqid_t)++tq->tq_n;
}

static void
dtrace_minix_taskq_run(void)
{
	struct taskq *tq = &dtrace_minix_taskq;
	task_func_t *func;
	void *arg;

	while (tq->tq_n > 0) {
		func = tq->tq_ent[0].func;
		arg = tq->tq_ent[0].arg;
		memmove(&tq->tq_ent[0], &tq->tq_ent[1],
		    --tq->tq_n * sizeof(tq->tq_ent[0]));
		func(arg);
	}
}

/*===========================================================================*
 *				Random numbers				     *
 *===========================================================================*/
/* splitmix64, with the TSC as the first seed. */
void
dtrace_minix_random(void *buf, size_t len)
{
	static uint64_t x;
	uint64_t z;
	size_t n;

	if (x == 0)
		x = mxdrv_tsc();
	while (len > 0) {
		z = (x += 0x9e3779b97f4a7c15ULL);
		z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
		z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
		z ^= z >> 31;
		n = MIN(len, sizeof(z));
		memcpy(buf, &z, n);
		buf = (char *)buf + n;
		len -= n;
	}
}

/*===========================================================================*
 *				Credentials and files			     *
 *===========================================================================*/
boolean_t
priv_policy_only(const cred_t *cr, int priv, boolean_t allzone)
{
	return cr->cr_euid == 0;
}

void
kauth_cred_hold(kauth_cred_t cr)
{
}

void
kauth_cred_free(kauth_cred_t cr)
{
}

int
kauth_cred_getgroups(kauth_cred_t cr, gid_t *gids, size_t n, int space)
{
	return 0;	/* the credentials have no supplementary groups */
}

int
kauth_cred_ismember_gid(kauth_cred_t cr, gid_t gid, int *result)
{
	*result = (gid == cr->cr_gid || gid == cr->cr_egid);
	return 0;
}

void
dtrace_minix_psignal(struct proc *p, int sig)
{
	mxdrv_signal(p->p_endpoint, sig);
}

struct trapframe *
lwp_trapframe(struct lwp *l)
{
	return NULL;
}

/*
 * The opens of the device. dtrace_open() makes a file with fd_allocfile()
 * and fd_clone(); the index of the file in the table is the clone minor.
 */
#define DTMX_NFILES	16
static struct file *dtrace_minix_files[DTMX_NFILES];
static int dtrace_minix_lastfd;		/* the file of the last open */
static struct file *dtrace_minix_newfile; /* made, but not in the table */

int
fd_allocfile(struct file **fpp, int *fdp)
{
	int i;

	for (i = 0; i < DTMX_NFILES; i++) {
		if (dtrace_minix_files[i] == NULL) {
			if ((*fpp = calloc(1, sizeof(**fpp))) == NULL)
				return ENOMEM;
			(*fpp)->f_minor = i;
			*fdp = i;
			dtrace_minix_newfile = *fpp;
			return 0;
		}
	}
	return ENFILE;
}

int
fd_clone(struct file *fp, int fd, int flags, const struct fileops *ops,
    void *data)
{
	fp->f_ops = ops;
	fp->f_data = data;
	dtrace_minix_files[fd] = fp;
	dtrace_minix_lastfd = fd;
	dtrace_minix_newfile = NULL;
	return 0;
}

/*===========================================================================*
 *				Copies					     *
 *===========================================================================*/
/* Copies for the ioctl calls: the process that called the driver. */
int
copyin(const void *uaddr, void *kaddr, size_t len)
{
	return mxdrv_copyin(uaddr, kaddr, len);
}

int
copyout(const void *kaddr, void *uaddr, size_t len)
{
	return mxdrv_copyout(kaddr, uaddr, len);
}

int
copyinstr(const void *uaddr, void *kaddr, size_t len, size_t *done)
{
	char *k = kaddr;
	size_t i;

	for (i = 0; i < len; i++) {
		if (mxdrv_copyin((const char *)uaddr + i, &k[i], 1) != 0)
			return EFAULT;
		if (k[i] == '\0') {
			if (done != NULL)
				*done = i + 1;
			return 0;
		}
	}
	return ENAMETOOLONG;
}

/*
 * The helper ioctl calls (user-level probes) copy from a process. The
 * driver has no user-level probes.
 */
int
copyin_pid(pid_t pid, const void *uaddr, void *kaddr, size_t len)
{
	return EFAULT;
}

/*
 * Copies in probe context: the process of the probe record. A fault sets
 * CPU_DTRACE_BADADDR, as a fault in the kernel does.
 */
static int
dtrace_minix_ufetch(uintptr_t uaddr, void *kaddr, size_t len,
    volatile uint16_t *flags)
{
	if (mxdrv_copyfrom(curproc->p_endpoint, uaddr, kaddr, len) == 0)
		return 0;
	*flags |= CPU_DTRACE_BADADDR;
	cpu_core[curcpu_id].cpuc_dtrace_illval = uaddr;
	return -1;
}

void
dtrace_copyin(uintptr_t uaddr, uintptr_t kaddr, size_t len,
    volatile uint16_t *flags)
{
	dtrace_minix_ufetch(uaddr, (void *)kaddr, len, flags);
}

#define DTMX_PAGE	4096	/* the smallest page size */

void
dtrace_copyinstr(uintptr_t uaddr, uintptr_t kaddr, size_t len,
    volatile uint16_t *flags)
{
	char *k = (char *)kaddr;
	size_t i, n;

	/* Copy in parts that do not cross a page: the string can end. */
	for (i = 0; i < len; i += n) {
		n = MIN(len - i, DTMX_PAGE - ((uaddr + i) & (DTMX_PAGE - 1)));
		if (dtrace_minix_ufetch(uaddr + i, k + i, n, flags) != 0)
			return;
		if (memchr(k + i, '\0', n) != NULL)
			return;
	}
}

/* The driver cannot write into a process in probe context. */
void
dtrace_copyout(uintptr_t kaddr, uintptr_t uaddr, size_t len,
    volatile uint16_t *flags)
{
	*flags |= CPU_DTRACE_BADADDR;
	cpu_core[curcpu_id].cpuc_dtrace_illval = uaddr;
}

void
dtrace_copyoutstr(uintptr_t kaddr, uintptr_t uaddr, size_t len,
    volatile uint16_t *flags)
{
	dtrace_copyout(kaddr, uaddr, len, flags);
}

#define DTMX_FUWORD(name, type)						\
type									\
name(void *uaddr)							\
{									\
	type v = 0;							\
	dtrace_minix_ufetch((uintptr_t)uaddr, &v, sizeof(v),		\
	    &cpu_core[curcpu_id].cpuc_dtrace_flags);			\
	return v;							\
}
DTMX_FUWORD(dtrace_fuword8, uint8_t)
DTMX_FUWORD(dtrace_fuword16, uint16_t)
DTMX_FUWORD(dtrace_fuword32, uint32_t)
DTMX_FUWORD(dtrace_fuword64, uint64_t)
DTMX_FUWORD(dtrace_fulword, uintptr_t)

/*===========================================================================*
 *				Processor and time			     *
 *===========================================================================*/
dtrace_icookie_t
dtrace_interrupt_disable(void)
{
	return 0;
}

void
dtrace_interrupt_enable(dtrace_icookie_t cookie)
{
}

void
dtrace_membar_producer(void)
{
	__sync_synchronize();
}

void
dtrace_membar_consumer(void)
{
	__sync_synchronize();
}

uint32_t
dtrace_cas32(uint32_t *target, uint32_t cmp, uint32_t new)
{
	return __sync_val_compare_and_swap(target, cmp, new);
}

void *
dtrace_casptr(volatile void *target, volatile void *cmp, volatile void *new)
{
	return __sync_val_compare_and_swap((void * volatile *)target,
	    (void *)cmp, (void *)new);
}

/* A cross call runs the function with the processor set as current. */
void
dtrace_xcall(processorid_t cpu, dtrace_xcall_t func, void *arg)
{
	int save = dtrace_minix_curcpu, i;

	for (i = 0; i < ncpu; i++) {
		if (cpu != DTRACE_CPUALL && cpu != i)
			continue;
		dtrace_minix_curcpu = i;
		func(arg);
	}
	dtrace_minix_curcpu = save;
}

/* The driver has one thread: no other processor is in probe context. */
void
dtrace_sync(void)
{
}

static hrtime_t
dtrace_minix_tsc2ns(uint64_t tsc)
{
	uint64_t f = dtrace_minix_tsc_freq;

	return (hrtime_t)((tsc / f) * NANOSEC + (tsc % f) * NANOSEC / f);
}

long long
dtrace_gethrtime(void)
{
	return dtrace_minix_tsc2ns(dtrace_minix_rec_tsc != 0 ?
	    dtrace_minix_rec_tsc : mxdrv_tsc());
}

long long
dtrace_gethrestime(void)
{
	return (hrtime_t)mxdrv_walltime_ns();
}

/*
 * Stacks and registers. The kernel writes the stacks into a record when the
 * probe fires (DTKE_KSTACK, DTKE_USTACK), and stack() and ustack() read
 * them from the record. Without a recorded user stack, the user stack of a
 * profile record has the program counter of the process.
 */
static const struct dtk_record *dtrace_minix_rec;
static uint64_t dtrace_minix_rec_upc;

uint64_t
dtrace_getarg(int arg, int aframes)
{
	return 0;
}

uintptr_t
dtrace_caller(int aframes)
{
	return (uintptr_t)-1;
}

ulong_t
dtrace_getreg(struct trapframe *tf, uint_t reg)
{
	return 0;
}

void
dtrace_getpcstack(pc_t *pcstack, int limit, int aframes, uint32_t *intrpc)
{
	const struct dtk_record *rec = dtrace_minix_rec;
	int i = 0;

	if (rec != NULL)
		for (; i < limit && i < (int)rec->dr_nkstack; i++)
			pcstack[i] = rec->dr_kstack[i];
	for (; i < limit; i++)
		pcstack[i] = 0;
}

int
dtrace_getstackdepth(int aframes)
{
	return dtrace_minix_rec != NULL ? dtrace_minix_rec->dr_nkstack : 0;
}

void
dtrace_getupcstack(uint64_t *pcstack, int limit)
{
	const struct dtk_record *rec = dtrace_minix_rec;
	int i = 0, j;

	if (limit > i)
		pcstack[i++] = (uint64_t)curproc->p_pid;
	if (rec != NULL && rec->dr_nustack > 0) {
		for (j = 0; i < limit && j < (int)rec->dr_nustack; j++)
			pcstack[i++] = rec->dr_ustack[j];
	} else if (limit > i && dtrace_minix_rec_upc != 0)
		pcstack[i++] = dtrace_minix_rec_upc;
	for (; i < limit; i++)
		pcstack[i] = 0;
}

void
dtrace_getufpstack(uint64_t *pcstack, uint64_t *fpstack, int limit)
{
	int i;

	dtrace_getupcstack(pcstack, limit);
	for (i = 0; i < limit; i++)
		fpstack[i] = 0;
}

int
dtrace_getustackdepth(void)
{
	if (dtrace_minix_rec != NULL && dtrace_minix_rec->dr_nustack > 0)
		return dtrace_minix_rec->dr_nustack;
	return dtrace_minix_rec_upc != 0 ? 1 : 0;
}

void
dtrace_probe_error(dtrace_state_t *state, dtrace_epid_t epid, int which,
    int fault, int fltoffs, uintptr_t illval)
{
	dtrace_probe(dtrace_probeid_error, (uintptr_t)state, epid, which,
	    fault, fltoffs);
}

/*===========================================================================*
 *				State workers				     *
 *===========================================================================*/
/*
 * The cleaner and the deadman of each tracing state. The alarm of the
 * driver calls dtmx_tick(), which runs each worker when its interval ends.
 */
struct dtrace_state_worker {
	void			(*w_fn)(dtrace_state_t *);
	dtrace_state_t		*w_state;
	hrtime_t		w_interval;
	hrtime_t		w_next;
	LIST_ENTRY(dtrace_state_worker) w_chain;
};
static LIST_HEAD(, dtrace_state_worker) dtrace_minix_workers =
    LIST_HEAD_INITIALIZER(dtrace_minix_workers);

struct dtrace_state_worker *
dtrace_state_worker_add(void (*fn)(dtrace_state_t *), dtrace_state_t *state,
    hrtime_t interval)
{
	struct dtrace_state_worker *w;

	if ((w = calloc(1, sizeof(*w))) == NULL)
		panic("dtrace: no memory for a state worker");
	w->w_fn = fn;
	w->w_state = state;
	w->w_interval = interval;
	w->w_next = dtrace_gethrtime() + interval;
	LIST_INSERT_HEAD(&dtrace_minix_workers, w, w_chain);
	return w;
}

void
dtrace_state_worker_remove(struct dtrace_state_worker *w)
{
	LIST_REMOVE(w, w_chain);
	free(w);
}

/*===========================================================================*
 *				Providers				     *
 *===========================================================================*/
static dtrace_pattr_t dtrace_minix_attr = {
{ DTRACE_STABILITY_EVOLVING, DTRACE_STABILITY_EVOLVING, DTRACE_CLASS_COMMON },
{ DTRACE_STABILITY_PRIVATE, DTRACE_STABILITY_PRIVATE, DTRACE_CLASS_UNKNOWN },
{ DTRACE_STABILITY_PRIVATE, DTRACE_STABILITY_PRIVATE, DTRACE_CLASS_UNKNOWN },
{ DTRACE_STABILITY_EVOLVING, DTRACE_STABILITY_EVOLVING, DTRACE_CLASS_COMMON },
{ DTRACE_STABILITY_EVOLVING, DTRACE_STABILITY_EVOLVING, DTRACE_CLASS_COMMON },
};

/* The number of enabled probes that use each kernel probe. */
static int dtrace_minix_kref[DTK_NPROBES];
static int dtrace_minix_kflags[DTK_NPROBES];	/* DTKE_ flags of the kernel */
static int dtrace_minix_kstacks[DTK_NPROBES];	/* DTKE_ stack flags */

static void
dtrace_minix_kprobe_set(int kprobe)
{
	int flags = 0;

	if (dtrace_minix_kref[kprobe] != 0)
		flags = DTKE_ON | dtrace_minix_kstacks[kprobe];
	if (flags != dtrace_minix_kflags[kprobe] &&
	    mxdrv_kprobe_enable(kprobe, flags) == 0)
		dtrace_minix_kflags[kprobe] = flags;
}

/* The framework calls this with dtrace_lock: only switch the probe. */
static void
dtrace_minix_kref_add(int kprobe, int n)
{
	dtrace_minix_kref[kprobe] += n;
	dtrace_minix_kprobe_set(kprobe);
}

/* The DTKE_ stack flags that the enabled ECBs of probe id need. */
static int
dtrace_minix_stack_flags(dtrace_id_t id)
{
	int flags = 0;

	if (id == 0)
		return 0;
	if (dtrace_probe_has_action(id, DTRACEACT_STACK))
		flags |= DTKE_KSTACK;
	if (dtrace_probe_has_action(id, DTRACEACT_USTACK) ||
	    dtrace_probe_has_action(id, DTRACEACT_JSTACK))
		flags |= DTKE_USTACK;
	return flags;
}

/*
 * The ipc provider. Arguments: arg0 the source endpoint, arg1 the
 * destination endpoint, arg2 the message type (send, receive) or the kernel
 * call number (kcall, kresult), arg3 the IPC call (send, receive) or the
 * result (kresult).
 */
static dtrace_provider_id_t dtrace_minix_ipc_id;
static dtrace_id_t dtrace_minix_ipc_probe[DTK_NPROBES];
static const char *const dtrace_minix_ipc_name[] = {
	[DTK_IPC_SEND] = "send",
	[DTK_IPC_RECEIVE] = "receive",
	[DTK_IPC_NOTIFY] = "notify",
	[DTK_IPC_KCALL] = "kcall",
	[DTK_IPC_KRESULT] = "kresult",
};

static void
dtrace_minix_ipc_provide(void *arg, dtrace_probedesc_t *desc)
{
	int i;

	if (desc != NULL)
		return;
	for (i = 0; i < (int)__arraycount(dtrace_minix_ipc_name); i++) {
		if (dtrace_minix_ipc_probe[i] != 0)
			continue;
		dtrace_minix_ipc_probe[i] = dtrace_probe_create(
		    dtrace_minix_ipc_id, "kernel", "",
		    dtrace_minix_ipc_name[i], 0, (void *)(intptr_t)i);
	}
}

static int
dtrace_minix_ipc_enable(void *arg, dtrace_id_t id, void *parg)
{
	dtrace_minix_kref_add((int)(intptr_t)parg, 1);
	return 0;
}

static void
dtrace_minix_ipc_disable(void *arg, dtrace_id_t id, void *parg)
{
	dtrace_minix_kref_add((int)(intptr_t)parg, -1);
}

static void
dtrace_minix_ipc_destroy(void *arg, dtrace_id_t id, void *parg)
{
	dtrace_minix_ipc_probe[(int)(intptr_t)parg] = 0;
}

static dtrace_pops_t dtrace_minix_ipc_pops = {
	.dtps_provide =		dtrace_minix_ipc_provide,
	.dtps_enable =		dtrace_minix_ipc_enable,
	.dtps_disable =		dtrace_minix_ipc_disable,
	.dtps_destroy =		dtrace_minix_ipc_destroy,
};

/*
 * The profile provider. profile-N fires on each CPU and tick-N fires on
 * CPU 0, N times each second. The kernel clock gives the events, thus the
 * interval is a number of clock ticks: N is at most the clock frequency
 * (hz), and the interval is hz / N ticks, rounded.
 * Arguments: arg0 0 (no kernel program counter), arg1 the program counter
 * of the process that the clock tick stopped.
 */
#define DTMX_NPROFILE	32
static dtrace_provider_id_t dtrace_minix_profile_id;
static struct dtrace_minix_profile {
	dtrace_id_t	dp_id;
	int		dp_ticks;		/* the interval in ticks */
	int		dp_allcpu;		/* profile-N, not tick-N */
	int		dp_enabled;
	int		dp_count[MAXCPUS];	/* ticks since it fired */
	char		dp_name[DTRACE_NAMELEN];
} dtrace_minix_profiles[DTMX_NPROFILE];

/* Get the interval in ns of a name suffix: "97", "100hz", "1s", "10ms". */
static hrtime_t
dtrace_minix_profile_interval(const char *s)
{
	static const struct {
		const char	*suffix;
		hrtime_t	mult;	/* 0: the value is a frequency */
	} units[] = {
		{ "", 0 }, { "hz", 0 }, { "ns", 1 }, { "nsec", 1 },
		{ "us", 1000 }, { "usec", 1000 }, { "ms", 1000000 },
		{ "msec", 1000000 }, { "s", NANOSEC }, { "sec", NANOSEC },
		{ "m", 60 * NANOSEC }, { "min", 60 * NANOSEC },
	};
	char *end;
	long v;
	size_t i;

	v = strtol(s, &end, 10);
	if (end == s || v <= 0)
		return 0;
	for (i = 0; i < __arraycount(units); i++) {
		if (strcmp(end, units[i].suffix) != 0)
			continue;
		return units[i].mult == 0 ? NANOSEC / v : v * units[i].mult;
	}
	return 0;
}

static void
dtrace_minix_profile_provide(void *arg, dtrace_probedesc_t *desc)
{
	static const char *const defaults[] = {
		"profile-97", "profile-1000", "tick-1", "tick-10",
		"tick-100", "tick-1s", "tick-10s",
	};
	struct dtrace_minix_profile *dp;
	const char *name, *suffix;
	hrtime_t interval;
	int allcpu;
	size_t i;

	if (desc == NULL) {
		/* Give the default probes. */
		for (i = 0; i < __arraycount(defaults); i++) {
			dtrace_probedesc_t d;

			memset(&d, 0, sizeof(d));
			strlcpy(d.dtpd_name, defaults[i], sizeof(d.dtpd_name));
			dtrace_minix_profile_provide(arg, &d);
		}
		return;
	}

	name = desc->dtpd_name;
	if (strncmp(name, "profile-", 8) == 0) {
		allcpu = 1;
		suffix = name + 8;
	} else if (strncmp(name, "tick-", 5) == 0) {
		allcpu = 0;
		suffix = name + 5;
	} else
		return;
	if ((interval = dtrace_minix_profile_interval(suffix)) == 0)
		return;
	if (dtrace_probe_lookup(dtrace_minix_profile_id, NULL, NULL,
	    __UNCONST(name)) != 0)
		return;

	for (i = 0; i < DTMX_NPROFILE; i++)
		if (dtrace_minix_profiles[i].dp_id == 0)
			break;
	if (i == DTMX_NPROFILE)
		return;
	dp = &dtrace_minix_profiles[i];
	memset(dp, 0, sizeof(*dp));
	strlcpy(dp->dp_name, name, sizeof(dp->dp_name));
	dp->dp_allcpu = allcpu;
	dp->dp_ticks = (int)((interval * hz + NANOSEC / 2) / NANOSEC);
	if (dp->dp_ticks < 1)
		dp->dp_ticks = 1;
	dp->dp_id = dtrace_probe_create(dtrace_minix_profile_id, NULL, NULL,
	    dp->dp_name, 0, dp);
}

static int
dtrace_minix_profile_enable(void *arg, dtrace_id_t id, void *parg)
{
	struct dtrace_minix_profile *dp = parg;

	memset(dp->dp_count, 0, sizeof(dp->dp_count));
	dp->dp_enabled = 1;
	dtrace_minix_kref_add(DTK_PROFILE_TICK, 1);
	return 0;
}

static void
dtrace_minix_profile_disable(void *arg, dtrace_id_t id, void *parg)
{
	struct dtrace_minix_profile *dp = parg;

	dp->dp_enabled = 0;
	dtrace_minix_kref_add(DTK_PROFILE_TICK, -1);
}

static void
dtrace_minix_profile_destroy(void *arg, dtrace_id_t id, void *parg)
{
	struct dtrace_minix_profile *dp = parg;

	dp->dp_id = 0;
}

static dtrace_pops_t dtrace_minix_profile_pops = {
	.dtps_provide =		dtrace_minix_profile_provide,
	.dtps_enable =		dtrace_minix_profile_enable,
	.dtps_disable =		dtrace_minix_profile_disable,
	.dtps_destroy =		dtrace_minix_profile_destroy,
};

/*===========================================================================*
 *				Calls from the driver			     *
 *===========================================================================*/
int
dtmx_init(int nc, int clockhz, uint64_t tsc_freq, int nkprobes,
	long physpages, long pagesize)
{
	dtrace_provider_id_t id;
	int i;

	if (nc < 1 || nc > MAXCPUS || nkprobes < DTK_NPROBES ||
	    physpages < 1 || pagesize < 1)
		return EINVAL;
	physmem = physpages;
	dtrace_minix_pagesize = pagesize;
	ncpu = nc;
	hz = clockhz;
	dtrace_minix_tsc_freq = tsc_freq > 0 ? tsc_freq : 1;
	for (i = 0; i < ncpu; i++) {
		dtrace_minix_cpus[i].ci_cpuid = i;
		dtrace_minix_cpus[i].ci_index = i;
		solaris_cpu[i].cpuid = i;
	}
	lwp0.l_cred = proc0.p_cred = cred0;
	dtrace_minix_rec_lwp.l_cred = dtrace_minix_rec_proc.p_cred =
	    &dtrace_minix_rec_cred;
	TAILQ_INSERT_TAIL(&module_list, &dtrace_minix_kmod, mod_chain);

	/* The rest is as dtrace_load() of NetBSD. */
	dtrace_taskq = taskq_create("dtrace_taskq", 1, maxclsyspri, 0, 0, 0);
	dtrace_arena = vmem_create("dtrace", 1, INT_MAX, 1, NULL, NULL, NULL,
	    0, VM_SLEEP, IPL_NONE);
	mutex_init(&dtrace_lock, "dtrace probe state", MUTEX_DEFAULT, NULL);
	mutex_init(&dtrace_provider_lock, "dtrace provider state",
	    MUTEX_DEFAULT, NULL);
	mutex_init(&dtrace_meta_lock, "dtrace meta-provider state",
	    MUTEX_DEFAULT, NULL);

	mutex_enter(&dtrace_provider_lock);
	mutex_enter(&dtrace_lock);
	mutex_enter(&cpu_lock);
	dtrace_state_cache = kmem_cache_create(
	    __UNCONST("dtrace_state_cache"),
	    sizeof(dtrace_dstate_percpu_t) * NCPU, DTRACE_STATE_ALIGN,
	    NULL, NULL, NULL, NULL, NULL, 0);
	dtrace_bymod = dtrace_hash_create(offsetof(dtrace_probe_t, dtpr_mod),
	    offsetof(dtrace_probe_t, dtpr_nextmod),
	    offsetof(dtrace_probe_t, dtpr_prevmod));
	dtrace_byfunc = dtrace_hash_create(offsetof(dtrace_probe_t, dtpr_func),
	    offsetof(dtrace_probe_t, dtpr_nextfunc),
	    offsetof(dtrace_probe_t, dtpr_prevfunc));
	dtrace_byname = dtrace_hash_create(offsetof(dtrace_probe_t, dtpr_name),
	    offsetof(dtrace_probe_t, dtpr_nextname),
	    offsetof(dtrace_probe_t, dtpr_prevname));
	(void) dtrace_register("dtrace", &dtrace_provider_attr,
	    DTRACE_PRIV_NONE, 0, &dtrace_provider_ops, NULL, &id);
	dtrace_probeid_begin = dtrace_probe_create((dtrace_provider_id_t)
	    dtrace_provider, NULL, NULL, "BEGIN", 0, NULL);
	dtrace_probeid_end = dtrace_probe_create((dtrace_provider_id_t)
	    dtrace_provider, NULL, NULL, "END", 0, NULL);
	dtrace_probeid_error = dtrace_probe_create((dtrace_provider_id_t)
	    dtrace_provider, NULL, NULL, "ERROR", 1, NULL);
	mutex_exit(&cpu_lock);
	mutex_exit(&dtrace_lock);
	mutex_exit(&dtrace_provider_lock);

	mutex_enter(&cpu_lock);
	for (i = 0; i < ncpu; i++)
		(void) dtrace_cpu_setup(CPU_CONFIG, i);
	mutex_exit(&cpu_lock);

	if (dtrace_register("ipc", &dtrace_minix_attr, DTRACE_PRIV_KERNEL,
	    NULL, &dtrace_minix_ipc_pops, NULL, &dtrace_minix_ipc_id) != 0)
		return ENOMEM;
	if (dtrace_register("profile", &dtrace_minix_attr, DTRACE_PRIV_USER,
	    NULL, &dtrace_minix_profile_pops, NULL,
	    &dtrace_minix_profile_id) != 0)
		return ENOMEM;
	return 0;
}

/* Open the device for a user. Return the clone minor, or an error < 0. */
int
dtmx_open(int minor, unsigned int uid)
{
	int r;

	dtrace_minix_cred0.cr_uid = dtrace_minix_cred0.cr_euid =
	    dtrace_minix_cred0.cr_svuid = uid;
	dtrace_minix_curlwp = &lwp0;
	r = dtrace_open(makedev(0, minor), 0, 0, &lwp0);
	/* If the open failed after fd_allocfile(), release the file. */
	free(dtrace_minix_newfile);
	dtrace_minix_newfile = NULL;
	dtrace_minix_taskq_run();
	return r != 0 ? -r : dtrace_minix_lastfd;
}

int
dtmx_close(int minor)
{
	struct file *fp;
	int r;

	if (minor < 0 || minor >= DTMX_NFILES ||
	    (fp = dtrace_minix_files[minor]) == NULL)
		return EINVAL;
	dtrace_minix_curlwp = &lwp0;
	r = dtrace_close(fp);
	dtrace_minix_files[minor] = NULL;
	free(fp);
	dtrace_minix_taskq_run();
	return r;
}

/*
 * Give the kernel the stack flags of each kernel probe. The kernel records
 * the stacks only for probes with stack() or ustack() actions. The driver
 * calls this after each ioctl of a consumer, without dtrace_lock.
 */
static void
dtrace_minix_sync_stacks(void)
{
	int i, kprobe;

	for (kprobe = 0; kprobe < DTK_NPROBES; kprobe++)
		dtrace_minix_kstacks[kprobe] = 0;
	for (kprobe = 0; kprobe < (int)__arraycount(dtrace_minix_ipc_name);
	    kprobe++)
		dtrace_minix_kstacks[kprobe] |=
		    dtrace_minix_stack_flags(dtrace_minix_ipc_probe[kprobe]);
	for (i = 0; i < DTMX_NPROFILE; i++)
		if (dtrace_minix_profiles[i].dp_enabled)
			dtrace_minix_kstacks[DTK_PROFILE_TICK] |=
			    dtrace_minix_stack_flags(
			    dtrace_minix_profiles[i].dp_id);
	for (kprobe = 0; kprobe < DTK_NPROBES; kprobe++)
		dtrace_minix_kprobe_set(kprobe);
}

int
dtmx_ioctl(int minor, unsigned long cmd, void *data)
{
	struct file *fp;
	int r;

	if (minor < 0 || minor >= DTMX_NFILES ||
	    (fp = dtrace_minix_files[minor]) == NULL)
		return EINVAL;
	dtrace_minix_curlwp = &lwp0;
	dtrace_minix_curcpu = 0;
	r = dtrace_ioctl(fp, cmd, data);
	dtrace_minix_taskq_run();
	dtrace_minix_sync_stacks();
	return r;
}

/* Return nonzero if tracing is on: the driver must read the records. */
int
dtmx_active(void)
{
	return dtrace_opens > 0;
}

/* Fire the probes of a kernel record, with the record as the context. */
void
dtmx_record(const struct dtk_record *rec)
{
	struct dtrace_minix_profile *dp;
	struct proc *p = &dtrace_minix_rec_proc;
	int i, cpu = rec->dr_cpu;

	if (cpu < 0 || cpu >= ncpu || rec->dr_probe >= DTK_NPROBES)
		return;

	p->p_endpoint = rec->dr_endpt;
	p->p_pid = mxdrv_pid(rec->dr_endpt);
	memcpy(p->p_comm, rec->dr_name, sizeof(p->p_comm));
	p->p_comm[sizeof(p->p_comm) - 1] = '\0';
	dtrace_minix_curlwp = &dtrace_minix_rec_lwp;
	dtrace_minix_curcpu = cpu;
	dtrace_minix_rec_tsc = rec->dr_tsc;
	dtrace_minix_rec = rec;
	dtrace_minix_rec_upc = 0;

	if (rec->dr_probe == DTK_PROFILE_TICK) {
		dtrace_minix_rec_upc = rec->dr_arg[0];
		for (i = 0; i < DTMX_NPROFILE; i++) {
			dp = &dtrace_minix_profiles[i];
			if (dp->dp_id == 0 || !dp->dp_enabled ||
			    (!dp->dp_allcpu && cpu != 0) ||
			    ++dp->dp_count[cpu] < dp->dp_ticks)
				continue;
			dp->dp_count[cpu] = 0;
			dtrace_probe(dp->dp_id, 0, rec->dr_arg[0], 0, 0, 0);
		}
	} else if (dtrace_minix_ipc_probe[rec->dr_probe] != 0) {
		dtrace_probe(dtrace_minix_ipc_probe[rec->dr_probe],
		    rec->dr_arg[0], rec->dr_arg[1], rec->dr_arg[2],
		    rec->dr_arg[3], rec->dr_arg[4]);
	}

	dtrace_minix_rec_tsc = 0;
	dtrace_minix_rec = NULL;
	dtrace_minix_rec_upc = 0;
	dtrace_minix_curcpu = 0;
	dtrace_minix_curlwp = &lwp0;
}

/* Run the state workers whose interval ended. */
void
dtmx_tick(void)
{
	struct dtrace_state_worker *w, *next;
	hrtime_t now = dtrace_gethrtime();

	for (w = LIST_FIRST(&dtrace_minix_workers); w != NULL; w = next) {
		next = LIST_NEXT(w, w_chain);
		if (now < w->w_next)
			continue;
		w->w_next = now + w->w_interval;
		w->w_fn(w->w_state);
	}
	dtrace_minix_taskq_run();
}
