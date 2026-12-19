/*
 * The FreeBSD kernel interfaces that libfbsdkpi does not give yet, in their
 * simplest correct form for a driver process:
 *
 * - sysctl(9): the nodes exist, but no program can read them. The MIB
 *   server is to publish them (docs/device-model.md).
 * - The kernel environment and the device hints are empty.
 * - devctl(4) events and devices (make_dev(9)) are not published.
 * - The address space of the "user" of copyin(9) and copyout(9) is the
 *   process itself.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/devctl.h>
#include <sys/domainset.h>
#include <sys/kenv.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/priv.h>
#include <sys/proc.h>
#include <sys/random.h>
#include <sys/sbuf.h>
#include <sys/sysctl.h>
#include <sys/uio.h>

/* sysctl(9) */
struct sysctl_oid_list sysctl__children = RB_INITIALIZER(&sysctl__children);
SYSCTL_ROOT_NODE(CTL_KERN, kern, CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "High kernel, proc, limits &c");
SYSCTL_ROOT_NODE(CTL_HW, hw, CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "hardware");
SYSCTL_ROOT_NODE(CTL_DEBUG, debug, CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "Debugging");

static MALLOC_DEFINE(M_SYSCTLOID, "sysctloid", "sysctl dynamic oids");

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

/* devctl(4) and the devices. */
void
devctl_notify(const char *system __unused, const char *subsystem __unused,
    const char *type __unused, const char *data __unused)
{
}

struct cdev *
make_dev_credf(int flags __unused, struct cdevsw *devsw __unused,
    int unit __unused, struct ucred *cr __unused, uid_t uid __unused,
    gid_t gid __unused, int mode __unused, const char *fmt __unused, ...)
{

	return (NULL);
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

/* copyin(9) and copyout(9): the "user" memory is in the process. */
int
copyin(const void * __restrict udaddr, void * __restrict kaddr, size_t len)
{

	memcpy(kaddr, udaddr, len);
	return (0);
}

int
copyout(const void * __restrict kaddr, void * __restrict udaddr, size_t len)
{

	memcpy(udaddr, kaddr, len);
	return (0);
}

int
copyinstr(const void * __restrict udaddr, void * __restrict kaddr,
    size_t len, size_t * __restrict done)
{
	const char *src = udaddr;
	char *dst = kaddr;
	size_t i;

	for (i = 0; i < len; i++) {
		dst[i] = src[i];
		if (src[i] == '\0') {
			if (done != NULL)
				*done = i + 1;
			return (0);
		}
	}
	if (done != NULL)
		*done = len;
	return (ENAMETOOLONG);
}

int
uiomove(void *cp, int n, struct uio *uio)
{
	struct iovec *iov;
	size_t cnt;

	while (n > 0 && uio->uio_resid > 0) {
		iov = uio->uio_iov;
		cnt = MIN(iov->iov_len, (size_t)n);
		if (cnt == 0) {
			uio->uio_iov++;
			uio->uio_iovcnt--;
			continue;
		}
		if (uio->uio_rw == UIO_READ)
			memcpy(iov->iov_base, cp, cnt);
		else
			memcpy(cp, iov->iov_base, cnt);
		iov->iov_base = (char *)iov->iov_base + cnt;
		iov->iov_len -= cnt;
		uio->uio_resid -= cnt;
		uio->uio_offset += cnt;
		cp = (char *)cp + cnt;
		n -= cnt;
	}
	return (0);
}
