/*
 * libfbsdvfs: functions of the FreeBSD kernel that a file system uses, in
 * the form that a process with one mount needs.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/limits.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mount.h>
#include <sys/mutex.h>
#include <sys/prng.h>
#include <sys/proc.h>
#include <sys/random.h>
#include <sys/sched.h>
#include <sys/smp.h>
#include <sys/smr.h>
#include <sys/signalvar.h>
#include <sys/stdarg.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/vmmeter.h>
#include <sys/vnode.h>

#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/vm_page.h>
#include <vm/vm_pageout.h>
#include <vm/vm_phys.h>

#include "fbsdvfs_host.h"

VFS_SMR_DECLARE;
#include "vfsshim.h"

struct thread0_storage thread0_st;
struct vmmeter vm_cnt;
domainset_t vm_severe_domains;
u_long	vm_kmem_size;
int	maxproc = 1024;
int	rebooting;
struct mount *rootdevmp;
static const char zero_data[ZERO_REGION_SIZE] __aligned(PAGE_SIZE);
const void *zero_region = zero_data;

SYSCTL_ROOT_NODE(CTL_VFS, vfs, CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "File system");
SYSCTL_ROOT_NODE(OID_AUTO, security, CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "Security");
SYSCTL_NODE(_security, OID_AUTO, bsd, CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "BSD security policy");
SYSCTL_NODE(_kern, OID_AUTO, features, CTLFLAG_RD | CTLFLAG_MPSAFE, 0,
    "Kernel Features");
SYSCTL_NODE(_debug, OID_AUTO, fail_point, CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "fail points");

/*
 * The limits of the vnodes and of the caches depend on the memory. The
 * free targets are those of the page daemon of FreeBSD (vm_pageout.c):
 * the ARC of ZFS gives memory back when VM has fewer free pages than
 * v_free_target (arc_available_memory()).
 */
static void
vmmeter_init(void *arg __unused)
{
	u_int pages;

	pages = vm_cnt.v_page_count = fbsdvfs_host_mem_pages();
	vm_kmem_size = (u_long)pages * PAGE_SIZE;
	vm_cnt.v_free_min = 4 + (pages > 1024 ? (pages - 1024) / 200 : 0);
	vm_cnt.v_free_reserved = vm_cnt.v_free_min / 2 + 7;
	vm_cnt.v_free_target = 4 * vm_cnt.v_free_min + vm_cnt.v_free_reserved;
}
SYSINIT(fbsdvfs_vmmeter, SI_SUB_VM, SI_ORDER_ANY, vmmeter_init, NULL);

/*
 * Time.
 */
void
getnanotime(struct timespec *tsp)
{

	nanotime(tsp);
}

/* time_second and time_uptime: a thread sets them. */
volatile time_t time_second = 1;
volatile time_t time_uptime = 1;

static void
time_set(void)
{
	struct timespec ts;

	nanotime(&ts);
	time_second = ts.tv_sec;
	nanouptime(&ts);
	time_uptime = ts.tv_sec + 1;
}

static void
time_thread(void *arg __unused)
{

	for (;;) {
		time_set();
		pause("time", hz / 4);
	}
}

static void
time_start(void *arg __unused)
{

	time_set();
	if (kthread_add(time_thread, NULL, NULL, NULL, 0, 0, "time") != 0)
		panic("fbsdvfs: no thread for the time");
}
SYSINIT(fbsdvfs_time, SI_SUB_KTHREAD_INIT, SI_ORDER_FIRST, time_start, NULL);

/*
 * The class of lockmgr(9) locks (kern_lock.c), which libfbsdkpi does not have.
 */
static void
lockmgr_class(void *arg __unused)
{
	int i;

	for (i = 0; i < LOCK_CLASS_MAX; i++)
		if (lock_classes[i] == NULL) {
			lock_classes[i] = &lock_class_lockmgr;
			return;
		}
	panic("fbsdvfs: no place for the lock class lockmgr");
}
SYSINIT(fbsdvfs_lockmgr, SI_SUB_LOCK, SI_ORDER_FIRST, lockmgr_class, NULL);

/*
 * The memory reclamation of the vnodes and the inodes. On FreeBSD, the zone
 * of the working directories has it (kern_descrip.c).
 */
static void
vfs_smr_init(void *arg __unused)
{

	vfs_smr = smr_create("vfs", 0, 0);
}
SYSINIT(fbsdvfs_smr, SI_SUB_LOCK, SI_ORDER_ANY, vfs_smr_init, NULL);

/*
 * Random numbers.
 */
void
arc4rand(void *ptr, u_int len, int reseed __unused)
{

	fbsdvfs_host_random(ptr, len);
}

uint32_t
arc4random(void)
{
	uint32_t v;

	fbsdvfs_host_random(&v, sizeof(v));
	return (v);
}

uint32_t
prng32_bounded(uint32_t bound)
{

	return (((uint64_t)arc4random() * bound) >> 32);
}

void
random_harvest_queue_(const void *entropy __unused, u_int size __unused,
    enum random_entropy_source origin __unused)
{
}

/*
 * Threads. The scheduler of MINIX-CS shares the CPU, and the threads get no
 * signals.
 */
struct lock_delay_config __read_frequently locks_delay = {
	.base = 1,
	.max = 256,
};
u_short	locks_delay_retries = 10;
u_short	locks_delay_loops = 10000;

void
lock_delay(struct lock_delay_arg *la)
{
	u_int i;

	for (i = la->delay; i > 0; i--)
		cpu_spinwait();
	la->spin_cnt += la->delay;
	la->delay <<= 1;
	if (la->delay > (u_int)la->config->max)
		la->delay = la->config->max;
}

bool
should_yield(void)
{

	return (false);
}

void
maybe_yield(void)
{
}

void
sched_nice(struct proc *p __unused, int nice __unused)
{
}

int
sigdeferstop_impl(int mode __unused)
{

	return (SIGDEFERSTOP_VAL_NCHG);
}

void
sigallowstop_impl(int prev __unused)
{
}

int
sig_intr(void)
{

	return (0);
}

void
kern_psignal(struct proc *p __unused, int sig __unused)
{
}

/* There is one CPU (machine/pcpu_aux.h): the rendezvous is complete. */
void
smp_rendezvous_cpus_retry(cpuset_t map __unused, void (*setup)(void *),
    void (*action)(void *), void (*teardown)(void *),
    void (*wait)(void *, int) __unused,
    struct smp_rendezvous_cpus_retry_arg *arg)
{

	smp_rendezvous(setup, action, teardown, arg);
}

void
smp_rendezvous_cpus_done(struct smp_rendezvous_cpus_retry_arg *arg __unused)
{
}

/* The locks of mtx_pool(9). */
#define MTX_POOL_SIZE	128		/* a power of 2 */

struct mtx_pool {
	struct mtx	mtx[MTX_POOL_SIZE];
};
static struct mtx_pool mtxpool_sleep_pool;
struct mtx_pool *mtxpool_sleep = &mtxpool_sleep_pool;

static void
mtx_pool_init(void *arg __unused)
{
	int i;

	for (i = 0; i < MTX_POOL_SIZE; i++)
		mtx_init(&mtxpool_sleep_pool.mtx[i], "sleep mtxpool", NULL,
		    MTX_DEF | MTX_NOWITNESS | MTX_QUIET);
}
SYSINIT(fbsdvfs_mtxpool, SI_SUB_MTX_POOL_DYNAMIC, SI_ORDER_FIRST,
    mtx_pool_init, NULL);

struct mtx *
mtx_pool_find(struct mtx_pool *pool, void *ptr)
{
	uintptr_t a = (uintptr_t)ptr;

	return (&pool->mtx[((a >> 7) ^ (a >> 14)) & (MTX_POOL_SIZE - 1)]);
}

/*
 * uio(9).
 */
struct uio *
cloneuio(struct uio *uiop)
{
	struct uio *uio;
	size_t iovlen = uiop->uio_iovcnt * sizeof(struct iovec);

	uio = malloc(iovlen + sizeof(*uio), M_IOV, M_WAITOK);
	*uio = *uiop;
	uio->uio_iov = (struct iovec *)(uio + 1);
	bcopy(uiop->uio_iov, uio->uio_iov, iovlen);
	return (uio);
}

void
freeuio(struct uio *uio)
{

	free(uio, M_IOV);
}

int
nullop(void)
{

	return (0);
}

int
uprintf(const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vprintf(fmt, ap);
	va_end(ap);
	return (n);
}

void
tablefull(const char *tab)
{

	printf("%s: table is full\n", tab);
}

void *
memcchr(const void *begin, int c, size_t n)
{
	const u_char *p;

	for (p = begin; n > 0; n--, p++)
		if (*p != (u_char)c)
			return (__DECONST(void *, p));
	return (NULL);
}
