/*
 * Kernel services of the NetBSD kernel programming interface: messages,
 * delays, memory, locks, threads and modules.
 */
#include <nbkpi.h>

#include <minix/sysutil.h>

kmutex_t proc_lock;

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

void *
kern_malloc(unsigned long size, int flags)
{
	void *p;

	if ((p = malloc(size)) == NULL && !(flags & M_NOWAIT))
		panic("kern_malloc: no memory for %lu bytes", size);
	if (p != NULL && (flags & M_ZERO))
		memset(p, 0, size);
	return p;
}

void *
kern_realloc(void *p, unsigned long size, int flags)
{
	if ((p = realloc(p, size)) == NULL && !(flags & M_NOWAIT))
		panic("kern_realloc: no memory for %lu bytes", size);
	return p;
}

void
kern_free(void *p)
{
	free(p);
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
