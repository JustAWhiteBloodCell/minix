/*
 * The basic FreeBSD kernel functions of libfbsdkpi: malloc(9), the console
 * output, panic(9), the current thread, and the start of the FreeBSD code
 * (SYSINIT and the modules).
 *
 * This file is compiled with the FreeBSD kernel headers. It uses the host
 * part of the shim (fbsdkpi_host.h) for the services of MINIX-CS.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/linker.h>
#include <sys/linker_set.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/pcpu.h>
#include <sys/proc.h>
#include <sys/sched.h>
#include <sys/smp.h>
#include <sys/stdarg.h>

#include <vm/vm.h>
#include <vm/vm_extern.h>

#include <fbsdkpi.h>
#include "fbsdkpi_host.h"
#include "shim.h"

MALLOC_DEFINE(M_DEVBUF, "devbuf", "device driver memory");
MALLOC_DEFINE(M_TEMP, "temp", "misc temporary data buffers");

int bootverbose;
int hz = 1000;
sbintime_t tick_sbt = SBT_1S / 1000;
cpuset_t all_cpus = CPUSET_T_INITIALIZER(1);

/*
 * malloc(9) and contigmalloc(9). The memory is the kernel memory of the
 * host part (host_mem.c): it is wired, and a block of at most one page is
 * physically contiguous. The type and the flags other than M_ZERO have no
 * effect: an allocation with M_NOWAIT can fail, and one with M_WAITOK
 * fails only when the process has no memory, which is a panic.
 */
void
malloc_init(void *data __unused)
{
}

void
malloc_uninit(void *data __unused)
{
}

void *
(malloc)(size_t size, struct malloc_type *type __unused, int flags)
{
	void *p;

	p = fbsdkpi_host_alloc(size, (flags & M_ZERO) != 0);
	if (p == NULL && (flags & M_WAITOK) != 0)
		panic("malloc: no memory for %zu bytes", size);
	return (p);
}

void *
malloc_domainset(size_t size, struct malloc_type *type,
    struct domainset *ds __unused, int flags)
{

	return ((malloc)(size, type, flags));
}

void *
mallocarray(size_t nmemb, size_t size, struct malloc_type *type, int flags)
{

	if (size != 0 && nmemb > SIZE_MAX / size)
		panic("mallocarray: %zu items of %zu bytes", nmemb, size);
	return ((malloc)(nmemb * size, type, flags));
}

void
free(void *addr, struct malloc_type *type __unused)
{

	fbsdkpi_host_free(addr);
}

void
zfree(void *addr, struct malloc_type *type __unused)
{

	if (addr != NULL)
		memset(addr, 0, fbsdkpi_host_alloc_size(addr));
	fbsdkpi_host_free(addr);
}

size_t
malloc_usable_size(const void *addr)
{

	return (addr == NULL ? 0 :
	    fbsdkpi_host_alloc_size(__DECONST(void *, addr)));
}

/* A block that is large enough stays; else the data moves. */
void *
realloc(void *addr, size_t size, struct malloc_type *type, int flags)
{
	size_t osize;
	void *p;

	if (addr == NULL)
		return ((malloc)(size, type, flags));
	osize = fbsdkpi_host_alloc_size(addr);
	if (size <= osize && size > osize / 2)
		return (addr);
	if ((p = (malloc)(size, type, flags)) == NULL)
		return (NULL);
	memcpy(p, addr, MIN(size, osize));
	fbsdkpi_host_free(addr);
	return (p);
}

void *
reallocf(void *addr, size_t size, struct malloc_type *type, int flags)
{
	void *p;

	p = realloc(addr, size, type, flags);
	if (p == NULL)
		fbsdkpi_host_free(addr);
	return (p);
}

/*
 * The memory of contigmalloc() is always zero when it is new: M_ZERO has no
 * effect. The low limit 'low' must be 0.
 */
void *
contigmalloc(unsigned long size, struct malloc_type *type __unused, int flags,
    vm_paddr_t low, vm_paddr_t high, unsigned long alignment,
    vm_paddr_t boundary)
{
	void *p;

	if (low != 0)
		p = NULL;
	else
		p = fbsdkpi_host_alloc_contig(size, high, alignment, boundary);
	if (p == NULL && (flags & M_WAITOK) != 0)
		panic("contigmalloc: no memory for %lu bytes below %#jx", size,
		    (uintmax_t)high);
	return (p);
}

void *
contigmalloc_domainset(unsigned long size, struct malloc_type *type,
    struct domainset *ds __unused, int flags, vm_paddr_t low, vm_paddr_t high,
    unsigned long alignment, vm_paddr_t boundary)
{

	return (contigmalloc(size, type, flags, low, high, alignment,
	    boundary));
}

void
contigfree(void *addr, unsigned long size __unused, struct malloc_type *type)
{

	free(addr, type);
}

/*
 * kmem(9). The memory attribute (cache mode) has no effect: the memory is
 * write-back memory.
 */
void *
kmem_alloc_contig(vm_size_t size, int flags, vm_paddr_t low, vm_paddr_t high,
    u_long alignment, vm_paddr_t boundary, vm_memattr_t memattr __unused)
{

	return (contigmalloc(size, M_DEVBUF, flags, low, high, alignment,
	    boundary));
}

void *
kmem_alloc_contig_domainset(struct domainset *ds __unused, vm_size_t size,
    int flags, vm_paddr_t low, vm_paddr_t high, u_long alignment,
    vm_paddr_t boundary, vm_memattr_t memattr)
{

	return (kmem_alloc_contig(size, flags, low, high, alignment, boundary,
	    memattr));
}

void *
kmem_alloc_attr(vm_size_t size, int flags, vm_paddr_t low, vm_paddr_t high,
    vm_memattr_t memattr)
{

	return (kmem_alloc_contig(size, flags, low, high, PAGE_SIZE, 0,
	    memattr));
}

void *
kmem_alloc_attr_domainset(struct domainset *ds __unused, vm_size_t size,
    int flags, vm_paddr_t low, vm_paddr_t high, vm_memattr_t memattr)
{

	return (kmem_alloc_attr(size, flags, low, high, memattr));
}

void *
kmem_malloc(vm_size_t size, int flags)
{

	return ((malloc)(round_page(size), M_DEVBUF, flags));
}

void *
kmem_malloc_domainset(struct domainset *ds __unused, vm_size_t size,
    int flags)
{

	return (kmem_malloc(size, flags));
}

void
kmem_free(void *addr, vm_size_t size __unused)
{

	fbsdkpi_host_free(addr);
}

char *
strdup_flags(const char *__restrict s, struct malloc_type *type, int flags)
{
	size_t len;
	char *p;

	len = strlen(s) + 1;
	p = (malloc)(len, type, flags);
	if (p != NULL)
		memcpy(p, s, len);
	return (p);
}

char *
strdup(const char *__restrict s, struct malloc_type *type)
{

	return (strdup_flags(s, type, M_WAITOK));
}

char *
strndup(const char *__restrict s, size_t maxlen, struct malloc_type *type)
{
	size_t len;
	char *p;

	len = strnlen(s, maxlen);
	p = (malloc)(len + 1, type, M_WAITOK);
	memcpy(p, s, len);
	p[len] = '\0';
	return (p);
}

/* vsnprintf(3) of libc: the shim functions below use it. */
int libc_vsnprintf(char *, size_t, const char *, va_list)
    __asm__("vsnprintf");

/*
 * snprintf(9) and vsnprintf(9). As kvprintf(9) of FreeBSD, they accept a
 * NULL format and write "(fmt null)": LinuxKPI gives the name of a device
 * as the format of the name of its kobject, and a device with no driver
 * (for example the ISA bridge that i915 finds with pci_get_class()) has no
 * name. vsnprintf(3) of libc reads the NULL format.
 */
int
vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{

	if (fmt == NULL)
		fmt = "(fmt null)\n";
	return (libc_vsnprintf(buf, size, fmt, ap));
}

int
snprintf(char *buf, size_t size, const char *fmt, ...)
{
	va_list ap;
	int len;

	va_start(ap, fmt);
	len = vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	return (len);
}

/*
 * The console output. The formats are those of vsnprintf(3) of libc; the
 * FreeBSD kernel formats %b and %D are not available.
 */
int
vprintf(const char *fmt, va_list ap)
{
	char buf[256], *p;
	va_list ap2;
	int len;

	va_copy(ap2, ap);
	len = vsnprintf(buf, sizeof(buf), fmt, ap2);
	va_end(ap2);
	if (len < 0)
		return (len);
	if ((size_t)len < sizeof(buf)) {
		fbsdkpi_host_write(buf, len);
		return (len);
	}
	p = fbsdkpi_host_alloc(len + 1, 0);
	if (p == NULL)
		return (-1);
	vsnprintf(p, len + 1, fmt, ap);
	fbsdkpi_host_write(p, len);
	fbsdkpi_host_free(p);
	return (len);
}

int
printf(const char *fmt, ...)
{
	va_list ap;
	int len;

	va_start(ap, fmt);
	len = vprintf(fmt, ap);
	va_end(ap);
	return (len);
}

void
vlog(int level __unused, const char *fmt, va_list ap)
{

	vprintf(fmt, ap);
}

void
log(int level, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vlog(level, fmt, ap);
	va_end(ap);
}

int
vasprintf(char **ret, struct malloc_type *type, const char *fmt, va_list ap)
{
	va_list ap2;
	int len;

	va_copy(ap2, ap);
	len = vsnprintf(NULL, 0, fmt, ap2);
	va_end(ap2);
	*ret = NULL;
	if (len < 0)
		return (len);
	*ret = (malloc)(len + 1, type, M_NOWAIT);
	if (*ret == NULL)
		return (-1);
	vsnprintf(*ret, len + 1, fmt, ap);
	return (len);
}

int
asprintf(char **ret, struct malloc_type *type, const char *fmt, ...)
{
	va_list ap;
	int len;

	va_start(ap, fmt);
	len = vasprintf(ret, type, fmt, ap);
	va_end(ap);
	return (len);
}

/* kvprintf(9) for the output functions of sbuf(9) and others. The radix
 * argument has no effect: it is for %r, which vsnprintf(3) does not have.
 */
int
kvprintf(char const *fmt, void (*func)(int, void *), void *arg,
    int radix __unused, va_list ap)
{
	char buf[256], *p;
	va_list ap2;
	int i, len;

	va_copy(ap2, ap);
	len = vsnprintf(buf, sizeof(buf), fmt, ap2);
	va_end(ap2);
	if (len < 0)
		return (len);
	p = buf;
	if ((size_t)len >= sizeof(buf)) {
		p = fbsdkpi_host_alloc(len + 1, 0);
		if (p == NULL)
			return (-1);
		vsnprintf(p, len + 1, fmt, ap);
	}
	for (i = 0; i < len; i++)
		func((unsigned char)p[i], arg);
	if (p != buf)
		fbsdkpi_host_free(p);
	return (len);
}

void
vpanic(const char *fmt, va_list ap)
{

	printf("panic: ");
	vprintf(fmt, ap);
	printf("\n");
	fbsdkpi_host_abort();
}

void
panic(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vpanic(fmt, ap);
}

/* random(9): a xorshift generator. It is not for cryptography. */
u_long
random(void)
{
	static uint64_t state = 0x9e3779b97f4a7c15ULL;
	uint64_t x;

	x = state;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	state = x;
	return ((u_long)(x >> 33));
}

/*
 * The current thread. Each POSIX thread that runs FreeBSD code gets a
 * struct thread when it first asks for it (proc.c).
 */

struct thread *
fbsdkpi_curthread(void)
{
	struct thread *td;

	td = fbsdkpi_host_get_self();
	if (td == NULL) {
		td = fbsdkpi_host_alloc(sizeof(*td), 1);
		if (td == NULL)
			panic("fbsdkpi_curthread: no memory");
		strlcpy(td->td_name, "fbsdkpi", sizeof(td->td_name));
		fbsdkpi_host_set_self(td);
		fbsdkpi_thread_link(td);
	}
	return (td);
}

/*
 * The virtual CPU (machine/pcpu_aux.h of the shim). The per-CPU data of
 * CPU 0 (DPCPU) is the data set itself: the offset of CPU 0 is 0.
 */
struct pcpu fbsdkpi_pcpu;
struct pcpu *cpuid_to_pcpu[MAXCPU] = { &fbsdkpi_pcpu };
uintptr_t dpcpu_off[MAXCPU];
int mp_ncpus = 1;
u_int mp_maxid = 0;

/* An element of the per-CPU data set: the linker then gives the limits of
 * the set, which sys/pcpu.h refers to.
 */
DPCPU_DEFINE_STATIC(int, fbsdkpi_dpcpu);

struct pcpu *
pcpu_find(u_int cpuid)
{

	return (cpuid == 0 ? &fbsdkpi_pcpu : NULL);
}

/*
 * A critical section holds the virtual CPU: the first critical_enter() of
 * a thread takes the CPU lock of the host part, and the last
 * critical_exit() releases it. A thread must not sleep in a critical
 * section (sleepq.c makes sure).
 */
void
critical_enter_KBI(void)
{
	struct thread *td = curthread;

	if (td->td_critnest++ == 0)
		fbsdkpi_host_cpu_lock();
}

void
critical_exit_KBI(void)
{
	struct thread *td = curthread;

	if (td->td_critnest == 0)
		panic("critical_exit: not in a critical section");
	if (--td->td_critnest == 0)
		fbsdkpi_host_cpu_unlock();
}

/* There is one CPU: a rendezvous runs the functions in this thread. */
void
smp_no_rendezvous_barrier(void *arg __unused)
{
}

void
smp_rendezvous(void (*setup)(void *), void (*action)(void *),
    void (*teardown)(void *), void *arg)
{

	critical_enter();
	if (setup != NULL && setup != smp_no_rendezvous_barrier)
		setup(arg);
	if (action != NULL)
		action(arg);
	if (teardown != NULL && teardown != smp_no_rendezvous_barrier)
		teardown(arg);
	critical_exit();
}

/* A thread can be bound only to CPU 0 (TDF_SCHED0: bound). */
void
sched_bind(struct thread *td, int cpu)
{

	if (cpu != 0)
		panic("sched_bind: there is no CPU %d", cpu);
	td->td_flags |= TDF_SCHED0;
}

void
sched_unbind(struct thread *td)
{

	td->td_flags &= ~TDF_SCHED0;
}

int
sched_is_bound(struct thread *td)
{

	return ((td->td_flags & TDF_SCHED0) != 0);
}

/*
 * The modules. The shim has no kernel linker: DECLARE_MODULE() registers
 * the module and sends MOD_LOAD at once. A program is one linker file,
 * and has no structure for it: THIS_MODULE of LinuxKPI is the address of
 * __this_linker_file.
 */
linker_file_t __this_linker_file;

void
module_register_init(const void *arg)
{
	const moduledata_t *data = arg;
	int error;

	if (data->evhand == NULL)
		return;
	error = data->evhand(NULL, MOD_LOAD, data->priv);
	if (error != 0)
		printf("module %s: load error %d\n", data->name, error);
}

/* SYSINIT: the functions run in the order of their subsystem and their
 * order in the subsystem, as in mi_startup().
 */
SET_DECLARE(sysinit_set, struct sysinit);

static int
sysinit_before(const struct sysinit *a, const struct sysinit *b)
{

	if (a->subsystem != b->subsystem)
		return (a->subsystem < b->subsystem);
	return (a->order < b->order);
}

void
fbsdkpi_init(void)
{
	struct sysinit **list, **sipp, *si;
	int i, j, n;

	fbsdkpi_clock_start();
	n = SET_COUNT(sysinit_set);
	if (n == 0)
		return;
	list = (malloc)(n * sizeof(*list), M_TEMP, M_WAITOK);
	i = 0;
	SET_FOREACH(sipp, sysinit_set)
		list[i++] = *sipp;
	/* Insertion sort: it keeps the order of the set for equal keys. */
	for (i = 1; i < n; i++) {
		si = list[i];
		for (j = i; j > 0 && sysinit_before(si, list[j - 1]); j--)
			list[j] = list[j - 1];
		list[j] = si;
	}
	for (i = 0; i < n; i++)
		list[i]->func(list[i]->udata);
	free(list, M_TEMP);
}
