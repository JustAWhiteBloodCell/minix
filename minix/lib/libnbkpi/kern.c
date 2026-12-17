/*
 * Kernel services of the NetBSD kernel programming interface: messages,
 * delays, memory, locks, threads and modules.
 */
#include <nbkpi.h>

#include <minix/sysutil.h>

void
delay(unsigned int us)
{
	micro_delay(us);
}

#define APRINT(name)							\
void									\
name(const char *fmt, ...)						\
{									\
	va_list ap;							\
									\
	va_start(ap, fmt);						\
	vprintf(fmt, ap);						\
	va_end(ap);							\
}
APRINT(aprint_normal)
APRINT(aprint_error)

/* The messages for the console only and for debugging are not printed. */
void
aprint_naive(const char *fmt, ...)
{
	(void)fmt;
}

void
aprint_debug(const char *fmt, ...)
{
	(void)fmt;
}

void
aprint_verbose(const char *fmt, ...)
{
	(void)fmt;
}

void *
kmem_alloc(size_t size, km_flag_t flags)
{
	void *p;

	p = malloc(size);
	if (p == NULL && (flags & KM_SLEEP))
		panic("kmem_alloc: no memory for %zu bytes", size);
	return p;
}

void *
kmem_zalloc(size_t size, km_flag_t flags)
{
	void *p;

	if ((p = kmem_alloc(size, flags)) != NULL)
		memset(p, 0, size);
	return p;
}

void
kmem_free(void *p, size_t size)
{
	(void)size;
	free(p);
}

/*
 * The process has one thread, thus a lock is never busy. The locks check
 * that the code enters and exits them in pairs, as the NetBSD kernel
 * does with LOCKDEBUG.
 */
void
mutex_init(kmutex_t *m, kmutex_type_t type, int ipl)
{
	(void)type;
	m->mtx_where = NULL;
	m->mtx_ipl = ipl;
	m->mtx_held = false;
}

void
mutex_destroy(kmutex_t *m)
{
	KASSERT(!m->mtx_held);
}

void
mutex_enter(kmutex_t *m)
{
	if (m->mtx_held)
		panic("mutex_enter: lock %p is held", m);
	m->mtx_held = true;
}

void
mutex_exit(kmutex_t *m)
{
	if (!m->mtx_held)
		panic("mutex_exit: lock %p is not held", m);
	m->mtx_held = false;
}

int
mutex_owned(const kmutex_t *m)
{
	return m->mtx_held;
}

void
cv_init(kcondvar_t *cv, const char *wmesg)
{
	cv->cv_wmesg = wmesg;
}

void
cv_destroy(kcondvar_t *cv)
{
	(void)cv;
}

/* With one thread, no other code can signal a condition variable. */
void
cv_wait(kcondvar_t *cv, kmutex_t *m)
{
	(void)m;
	panic("cv_wait(%s): the process has one thread", cv->cv_wmesg);
}

int
cv_timedwait(kcondvar_t *cv, kmutex_t *m, int ticks)
{
	(void)m; (void)ticks;
	panic("cv_timedwait(%s): the process has one thread", cv->cv_wmesg);
}

void
cv_signal(kcondvar_t *cv)
{
	(void)cv;
}

void
cv_broadcast(kcondvar_t *cv)
{
	(void)cv;
}

/*
 * The process has one thread. A driver that cannot create its thread
 * continues without it (hdafg: without the polling of the jacks).
 */
int
kthread_create(int pri, int flags, void *ci, void (*func)(void *),
    void *arg, lwp_t **lp, const char *fmt, ...)
{
	(void)pri; (void)flags; (void)ci; (void)func; (void)arg; (void)fmt;
	*lp = NULL;
	return EOPNOTSUPP;
}

void
kthread_exit(int ecode)
{
	panic("kthread_exit(%d): the process has no kernel threads", ecode);
}

int
kthread_join(lwp_t *l)
{
	(void)l;
	return ESRCH;
}

/* The registered modules. */
static struct module {
	const char	*name;
	int		(*modcmd)(modcmd_t, void *);
	bool		loaded;
} modules[8];
static int nmodules;

void
nbkpi_module_register(const char *name, int (*modcmd)(modcmd_t, void *))
{
	if (nmodules == __arraycount(modules))
		panic("nbkpi_module_register: too many modules (%s)", name);
	modules[nmodules].name = name;
	modules[nmodules].modcmd = modcmd;
	nmodules++;
}

int
module_autoload(const char *name, int class)
{
	struct module *mod;
	int error;

	(void)class;
	for (mod = modules; mod < &modules[nmodules]; mod++) {
		if (strcmp(mod->name, name) != 0)
			continue;
		if (mod->loaded)
			return 0;
		if ((error = mod->modcmd(MODULE_CMD_INIT, NULL)) == 0)
			mod->loaded = true;
		return error;
	}
	return ENOENT;
}

/*
 * An ioctl request of MINIX copies only the structure of the request. The
 * property list of a struct plistref is in other memory of the caller,
 * thus the driver cannot get it.
 */
int
prop_dictionary_copyin_ioctl(const struct plistref *pref, u_long cmd,
    prop_dictionary_t *dictp)
{
	(void)pref; (void)cmd; (void)dictp;
	return ENOTTY;
}

int
prop_dictionary_copyout_ioctl(struct plistref *pref, u_long cmd,
    prop_dictionary_t dict)
{
	(void)pref; (void)cmd; (void)dict;
	return ENOTTY;
}
