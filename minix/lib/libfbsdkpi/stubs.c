/*
 * The FreeBSD kernel interfaces that libfbsdkpi does not give yet, in their
 * simplest correct form for a driver process:
 *
 * - sysctl(9): the nodes exist, but no program can read them. The MIB
 *   server is to publish them (docs/device-model.md).
 * - The kernel environment and the device hints are empty.
 * - devctl(4) events are not published.
 * - The address space of the "user" of copyin(9) and copyout(9) is the
 *   process itself, except in a request of the character driver
 *   (cdev.c) and in a server that sets fbsdkpi_user_copy.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/caprights.h>
#include <sys/conf.h>
#include <sys/devctl.h>
#include <sys/domainset.h>
#include <sys/filio.h>
#include <sys/kenv.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/priv.h>
#include <sys/proc.h>
#include <sys/random.h>
#include <sys/rtprio.h>
#include <sys/sbuf.h>
#include <sys/sysctl.h>
#include <sys/uio.h>

#include "fbsdkpi_copy.h"
#include "shim.h"

/* sysctl(9) */
struct sysctl_oid_list sysctl__children = RB_INITIALIZER(&sysctl__children);
SYSCTL_ROOT_NODE(OID_AUTO, compat, CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "Compatibility code");
SYSCTL_ROOT_NODE(CTL_KERN, kern, CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "High kernel, proc, limits &c");
SYSCTL_ROOT_NODE(CTL_HW, hw, CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "hardware");
SYSCTL_ROOT_NODE(CTL_DEBUG, debug, CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "Debugging");

static MALLOC_DEFINE(M_SYSCTLOID, "sysctloid", "sysctl dynamic oids");

/* The children of a node, in the order of their numbers. */
RB_GENERATE(sysctl_oid_list, sysctl_oid, oid_link, cmp_sysctl_oid);

struct sysctl_oid *
sysctl_add_oid(struct sysctl_ctx_list *clist,
    struct sysctl_oid_list *parent, int nbr, const char *name, int kind,
    void *arg1, intmax_t arg2, int (*handler)(SYSCTL_HANDLER_ARGS),
    const char *fmt, const char *descr __unused, const char *label __unused)
{
	struct sysctl_oid *oidp;

	oidp = malloc(sizeof(*oidp), M_SYSCTLOID, M_WAITOK | M_ZERO);
	RB_INIT(&oidp->oid_children);
	oidp->oid_parent = parent;
	oidp->oid_number = nbr;
	oidp->oid_kind = CTLFLAG_DYN | kind;
	oidp->oid_arg1 = arg1;
	oidp->oid_arg2 = arg2;
	oidp->oid_name = strdup(name, M_SYSCTLOID);
	oidp->oid_handler = handler;
	oidp->oid_fmt = fmt;
	if (clist != NULL)
		sysctl_ctx_entry_add(clist, oidp);
	return (oidp);
}

void
sysctl_rename_oid(struct sysctl_oid *oidp, const char *name)
{
	const char *old;

	old = oidp->oid_name;
	oidp->oid_name = strdup(name, M_SYSCTLOID);
	free(__DECONST(char *, old), M_SYSCTLOID);
}

int
sysctl_ctx_init(struct sysctl_ctx_list *clist)
{

	TAILQ_INIT(clist);
	return (0);
}

struct sysctl_ctx_entry *
sysctl_ctx_entry_add(struct sysctl_ctx_list *clist, struct sysctl_oid *oidp)
{
	struct sysctl_ctx_entry *e;

	e = malloc(sizeof(*e), M_SYSCTLOID, M_WAITOK);
	e->entry = oidp;
	TAILQ_INSERT_HEAD(clist, e, link);
	return (e);
}

int
sysctl_ctx_free(struct sysctl_ctx_list *clist)
{
	struct sysctl_ctx_entry *e, *next;

	TAILQ_FOREACH_SAFE(e, clist, link, next) {
		free(__DECONST(char *, e->entry->oid_name), M_SYSCTLOID);
		free(e->entry, M_SYSCTLOID);
		free(e, M_SYSCTLOID);
	}
	TAILQ_INIT(clist);
	return (0);
}

int
sysctl_handle_int(SYSCTL_HANDLER_ARGS)
{

	return (EOPNOTSUPP);
}

int
sysctl_handle_bool(SYSCTL_HANDLER_ARGS)
{

	return (EOPNOTSUPP);
}

int
sysctl_handle_long(SYSCTL_HANDLER_ARGS)
{

	return (EOPNOTSUPP);
}

int
sysctl_handle_64(SYSCTL_HANDLER_ARGS)
{

	return (EOPNOTSUPP);
}

int
sysctl_handle_string(SYSCTL_HANDLER_ARGS)
{

	return (EOPNOTSUPP);
}

int
sysctl_handle_opaque(SYSCTL_HANDLER_ARGS)
{

	return (EOPNOTSUPP);
}

/*
 * The nodes are not in the tree of their parent: a removal does nothing.
 * The memory of a node goes back at sysctl_ctx_free() of its context.
 */
int
sysctl_remove_oid(struct sysctl_oid *oidp __unused, int del __unused,
    int recurse __unused)
{

	return (0);
}

int
sysctl_remove_name(struct sysctl_oid *parent __unused,
    const char *name __unused, int del __unused, int recurse __unused)
{

	return (0);
}

/* The nodes of a module (sysctl_register_oid(9)): no program reads them. */
void
sysctl_wlock(void)
{
}

void
sysctl_wunlock(void)
{
}

void
sysctl_register_oid(struct sysctl_oid *oidp __unused)
{
}

void
sysctl_unregister_oid(struct sysctl_oid *oidp __unused)
{
}

struct sbuf *
sbuf_new_for_sysctl(struct sbuf *s, char *buf, int length,
    struct sysctl_req *req __unused)
{

	return (sbuf_new(s, buf, length, SBUF_FIXEDLEN));
}

/* sbuf_printf_drain: the drain of sbuf(9) to the console. */
int
sbuf_printf_drain(void *arg, const char *data, int len)
{
	size_t *retvalptr = arg;
	int r;

	r = printf("%.*s", len, data);
	if (r < 0)
		return (-EIO);
	if (retvalptr != NULL)
		*retvalptr += r;
	return (len);
}

/* The kernel environment and the device hints. */
struct mtx kenv_lock;
MTX_SYSINIT(kenv_lock, &kenv_lock, "kernel environment", MTX_DEF);
char *kern_envp;
char *md_envp;
/* The dynamic environment is a list that ends with NULL. subr_hints.c
 * reads it after the SYSINIT static_hints_to_env().
 */
static char *kenv_empty[1];
char **kenvp = kenv_empty;
char static_hints[] = "";

int
kern_setenv(const char *name __unused, const char *value __unused)
{

	return (-1);
}

int
kern_unsetenv(const char *name __unused)
{

	return (-1);
}

int
testenv(const char *name __unused)
{

	return (0);
}

char *
kern_getenv(const char *name __unused)
{

	return (NULL);
}

void
freeenv(char *env __unused)
{
}

/* The getenv_*() functions give 0: the variable is not set. */
int
getenv_int(const char *name __unused, int *data __unused)
{

	return (0);
}

int
getenv_uint(const char *name __unused, unsigned int *data __unused)
{

	return (0);
}

int
getenv_long(const char *name __unused, long *data __unused)
{

	return (0);
}

int
getenv_ulong(const char *name __unused, unsigned long *data __unused)
{

	return (0);
}

int
getenv_int64(const char *name __unused, int64_t *data __unused)
{

	return (0);
}

int
getenv_uint64(const char *name __unused, uint64_t *data __unused)
{

	return (0);
}

int
getenv_quad(const char *name __unused, quad_t *data __unused)
{

	return (0);
}

int
getenv_bool(const char *name __unused, bool *data __unused)
{

	return (0);
}

int
getenv_string(const char *name __unused, char *data __unused,
    int size __unused)
{

	return (0);
}

/* devctl(4) and the devices. */
void
devctl_notify(const char *system __unused, const char *subsystem __unused,
    const char *type __unused, const char *data __unused)
{
}

/* A process does not count as interrupts enabled at a later time: the
 * hook runs at once.
 */
void
config_intrhook_oneshot(ich_func_t func, void *arg)
{

	func(arg);
}

int
priv_check(struct thread *td __unused, int priv __unused)
{

	return (0);
}

/* The entropy that drivers give is not collected. */
u_int hc_source_mask;

void
random_harvest_direct_(const void *entropy __unused, u_int size __unused,
    enum random_entropy_source origin __unused)
{
}

struct domainset domainset_prefer[MAXMEMDOM];
struct domainset domainset_roundrobin;

/* The user memory of a server (fbsdkpi_copy.h). */
int (*fbsdkpi_user_copy)(const void *, void *, unsigned long, int);

/*
 * copyin(9) and copyout(9): the "user" memory of a request of the
 * character driver, else memory of the process.
 */
int
copyin(const void * __restrict udaddr, void * __restrict kaddr, size_t len)
{
	int error;

	if (fbsdkpi_cdev_copy(udaddr, kaddr, len, 0, &error))
		return (error);
	if (fbsdkpi_user_copy != NULL)
		return (fbsdkpi_user_copy(udaddr, kaddr, len, 0));
	memcpy(kaddr, udaddr, len);
	return (0);
}

/* The copies of the shim do not sleep for a page fault. */
int
copyin_nofault(const void * __restrict udaddr, void * __restrict kaddr,
    size_t len)
{

	return (copyin(udaddr, kaddr, len));
}

int
copyout_nofault(const void * __restrict kaddr, void * __restrict udaddr,
    size_t len)
{

	return (copyout(kaddr, udaddr, len));
}

int
copyout(const void * __restrict kaddr, void * __restrict udaddr, size_t len)
{
	int error;

	if (fbsdkpi_cdev_copy(udaddr, __DECONST(void *, kaddr), len, 1,
	    &error))
		return (error);
	if (fbsdkpi_user_copy != NULL)
		return (fbsdkpi_user_copy(udaddr, __DECONST(void *, kaddr),
		    len, 1));
	memcpy(udaddr, kaddr, len);
	return (0);
}

/*
 * The string can be in a different process, thus copyin() reads it. The end of
 * the string is not known: a read stays in one page, because the next page can
 * be missing.
 */
int
copyinstr(const void * __restrict udaddr, void * __restrict kaddr,
    size_t len, size_t * __restrict done)
{
	const char *src = udaddr;
	char *dst = kaddr, *end;
	size_t n, pos;
	int error;

	for (pos = 0; pos < len; pos += n) {
		n = MIN(len - pos,
		    PAGE_SIZE - ((uintptr_t)(src + pos) & PAGE_MASK));
		if ((error = copyin(src + pos, dst + pos, n)) != 0)
			return (error);
		if ((end = memchr(dst + pos, '\0', n)) != NULL) {
			if (done != NULL)
				*done = end - dst + 1;
			return (0);
		}
	}
	if (done != NULL)
		*done = len;
	return (ENAMETOOLONG);
}

/* kcmp(2): the order of two kernel objects. */
int
kcmp_cmp(uintptr_t a, uintptr_t b)
{

	if (a == b)
		return (0);
	return (a < b ? 1 : 2);
}

void *
fiodgname_buf_get_ptr(void *fgnp, u_long com __unused)
{

	return (((struct fiodgname_arg *)fgnp)->buf);
}

int
subyte(volatile void *base, int byte)
{

	*(volatile uint8_t *)base = (uint8_t)byte;
	return (0);
}

int
suword64(volatile void *base, int64_t word)
{

	*(volatile int64_t *)base = word;
	return (0);
}

int
uiomove(void *cp, int n, struct uio *uio)
{
	struct iovec *iov;
	size_t cnt;
	int error;

	while (n > 0 && uio->uio_resid > 0) {
		iov = uio->uio_iov;
		cnt = MIN(iov->iov_len, (size_t)n);
		if (cnt == 0) {
			uio->uio_iov++;
			uio->uio_iovcnt--;
			continue;
		}
		error = 0;
		switch (uio->uio_segflg) {
		case UIO_USERSPACE:
			if (uio->uio_rw == UIO_READ)
				error = copyout(cp, iov->iov_base, cnt);
			else
				error = copyin(iov->iov_base, cp, cnt);
			break;
		case UIO_SYSSPACE:
			if (uio->uio_rw == UIO_READ)
				memcpy(iov->iov_base, cp, cnt);
			else
				memcpy(cp, iov->iov_base, cnt);
			break;
		case UIO_NOCOPY:	/* only skip the data */
			break;
		}
		if (error != 0)
			return (error);
		iov->iov_base = (char *)iov->iov_base + cnt;
		iov->iov_len -= cnt;
		uio->uio_resid -= cnt;
		uio->uio_offset += cnt;
		cp = (char *)cp + cnt;
		n -= cnt;
	}
	return (0);
}

/* panic(9) stops the process: no code runs after a panic. */
const char *panicstr;

/* The rights of a file descriptor without capabilities (capsicum(4)). */
const cap_rights_t cap_no_rights;

/*
 * malloc(9) of the shim gives the size that the caller asks for: the
 * usable size of a block is its size.
 */
size_t
malloc_size(size_t size)
{

	return (size);
}

/*
 * The threads of the shim are POSIX threads of the process, with the
 * scheduling of the process: a real-time priority has no priority of its
 * own.
 */
int
rtp_to_pri(struct rtprio *rtp __unused, struct thread *td __unused)
{

	return (0);
}

/*
 * The I2C bus of ACPI (acpi_iicbus(4)): the shim has no ACPI, thus the
 * driver attaches to no device.
 */
static int
acpi_iicbus_probe(device_t dev __unused)
{

	return (ENXIO);
}

static device_method_t acpi_iicbus_methods[] = {
	DEVMETHOD(device_probe,	acpi_iicbus_probe),
	DEVMETHOD_END
};

driver_t acpi_iicbus_driver = {
	.name = "acpi_iicbus",
	.methods = acpi_iicbus_methods,
	.size = 0,
};
