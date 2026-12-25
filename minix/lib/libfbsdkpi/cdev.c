/*
 * Character devices: make_dev(9) and destroy_dev(9), and the FreeBSD part
 * of the character driver of the process (see host_cdev.c).
 *
 * The shim keeps the devices of the process in a list (by name). A device
 * stays in the list until destroy_dev() and its last reference (dev_rel())
 * go. As in FreeBSD, a device is also in the list of its cdevsw (d_devs,
 * through si_list): LinuxKPI finds the devices of a Linux major there. Each
 * device has a minor and a vnode (v_rdev). A device gets the lowest free
 * minor, but the program can keep the minors 0 to N-1 for the devices
 * "drm/0" to "drm/N-1" (fbsdkpi_cdev_fixed_minors()): the minor of a
 * Linux device of a major (LinuxKPI names it "NAME/MINOR") is then its Linux
 * minor, and a device node can have a fixed minor.
 *
 * make_dev_alias(9) gives a device one more name, with a minor of its own:
 * an open of that minor opens the device. The alias is not a device of its
 * own: make_dev_alias() gives the device, and the alias goes with the
 * device.
 *
 * An open of a device makes a struct file with a minor of its own (from
 * CDEV_CLONE_BASE), as devfs makes a file: d_fdopen() of the driver can
 * replace the file operations (LinuxKPI does), else the file operations
 * are devfs_ops_f, which call the cdevsw of the device. The requests of the
 * file go to fo_read(), fo_write(), fo_ioctl(), fo_poll() and fo_mmap(),
 * with td_fpop set to the file (devfs_get_cdevpriv()). The close of the open
 * file releases its reference; the last reference calls fo_close() and the
 * destructor of the private data of the file.
 *
 * Worker threads run the requests. For read and write, the "user" address
 * of the uio is an offset in the grant of the request; for ioctl, the data
 * goes through the grant, and the addresses in the data are addresses of
 * the user process (copyin(9), copyout(9)). An mmap ends in
 * vm_mmap_object() (vmpage.c), which gives the memory object for the
 * reply.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/condvar.h>
#include <sys/conf.h>
#include <sys/event.h>
#include <sys/fcntl.h>
#include <sys/file.h>
#include <sys/filedesc.h>
#include <sys/filio.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mman.h>
#include <sys/mutex.h>
#include <sys/poll.h>
#include <sys/proc.h>
#include <sys/queue.h>
#include <sys/refcount.h>
#include <sys/selinfo.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/unistd.h>
#include <sys/vnode.h>

#include <sys/pctrie.h>
#include <sys/rwlock.h>

#include <vm/vm.h>
#include <vm/vm_extern.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vm_pager.h>

#include <sys/stdarg.h>

#include "fbsdkpi_host.h"
#include "include/fbsdkpi.h"
#include "shim.h"

/*
 * The minors of the devices and of their aliases. A minor of MINIX-CS has
 * 20 bits. The DRM core makes 256 devices at its start (all the minors of
 * the DRM major), thus a DRM driver needs more than 256.
 */
#define CDEV_NMINOR	1024
#define CDEV_CLONE_BASE	CDEV_NMINOR	/* the first minor of an open file */
#define CDEV_WORKERS	4	/* the worker threads */

static MALLOC_DEFINE(M_CDEV, "cdev", "character devices");

static struct mtx devmtx;
MTX_SYSINIT(devmtx, &devmtx, "cdev", MTX_DEF);
static struct cdev *cdev_minor[CDEV_NMINOR];

/* The prefix of the devices with fixed minors, and their number. */
static char cdev_fixed_prefix[SPECNAMELEN + 1];
static int cdev_fixed_n;

static int fbsdkpi_cdev_minor_locked(struct cdev *dev);

/* A name of make_dev_alias(9). */
struct cdev_alias {
	LIST_ENTRY(cdev_alias) link;
	struct cdev	*dev;
	int		 minor;
	char		 name[SPECNAMELEN + 1];
};
static LIST_HEAD(, cdev_alias) cdev_aliases =
    LIST_HEAD_INITIALIZER(cdev_aliases);

/* A device and its vnode. */
struct cdev_store {
	struct cdev	dev;
	struct vnode	vnode;
	LIST_ENTRY(cdev_store) link;	/* in cdev_list */
};
static LIST_HEAD(, cdev_store) cdev_list = LIST_HEAD_INITIALIZER(cdev_list);

/* The generation of the set of devices and aliases, with dev_lock(). */
static unsigned int cdev_gen;

/* The functions of the host part (fbsdkpi_cdev_init()). */
static const struct fbsdkpi_cdev_host *cdev_host;

static void	cdev_nodes_changed(void);

/* The device with the name, or NULL. Call with dev_lock(). */
static struct cdev *
cdev_by_name(const char *name)
{
	struct cdev_store *cs;

	LIST_FOREACH(cs, &cdev_list, link)
		if (strcmp(cs->dev.si_name, name) == 0)
			return (&cs->dev);
	return (NULL);
}

static struct vnode *
cdev_vnode(struct cdev *dev)
{

	return (&__containerof(dev, struct cdev_store, dev)->vnode);
}

/*
 * The vnode of a device has only a reference count, and goes with its device.
 * vref() and vrele() of a program with libfbsdvfs are for the vnodes of a file
 * system: they call the operations of the vnode, which this one does not have.
 */
static void
cdev_vnode_ref(struct vnode *vp)
{

	refcount_acquire(&vp->v_usecount);
}

static void
cdev_vnode_rele(struct vnode *vp)
{

	refcount_release(&vp->v_usecount);
}

void
dev_lock(void)
{

	mtx_lock(&devmtx);
}

void
dev_unlock(void)
{

	mtx_unlock(&devmtx);
}

void
dev_refl(struct cdev *dev)
{

	mtx_assert(&devmtx, MA_OWNED);
	dev->si_refcount++;
}

void
dev_ref(struct cdev *dev)
{

	dev_lock();
	dev_refl(dev);
	dev_unlock();
}

void
dev_rel(struct cdev *dev)
{
	int last;

	dev_lock();
	last = --dev->si_refcount == 0 && (dev->si_flags & SI_NAMED) == 0;
	dev_unlock();
	if (last)
		free(dev, M_CDEV);
}

const char *
devtoname(struct cdev *dev)
{

	return (dev->si_name);
}

/* The largest transfer of one read(2) or write(2) of a device. */
size_t
devfs_iosize_max(void)
{

	return (INT_MAX);
}

void
make_dev_args_init_impl(struct make_dev_args *args, size_t sz)
{

	bzero(args, sz);
	args->mda_size = sz;
}

/* The functions of a cdevsw that the driver does not give (prep_cdevsw). */
static int
cdev_null_open(struct cdev *dev __unused, int oflags __unused,
    int devtype __unused, struct thread *td __unused)
{

	return (0);
}

static int
cdev_null_close(struct cdev *dev __unused, int fflag __unused,
    int devtype __unused, struct thread *td __unused)
{

	return (0);
}

static int
cdev_no_rw(struct cdev *dev __unused, struct uio *uio __unused,
    int ioflag __unused)
{

	return (ENODEV);
}

static int
cdev_no_ioctl(struct cdev *dev __unused, u_long cmd __unused,
    caddr_t data __unused, int fflag __unused, struct thread *td __unused)
{

	return (ENODEV);
}

static int
cdev_no_poll(struct cdev *dev __unused, int events, struct thread *td __unused)
{

	/* As poll_no_poll(): the device is always ready. */
	if ((events & ~POLLSTANDARD) != 0)
		return (POLLNVAL);
	return (events & (POLLIN | POLLOUT | POLLRDNORM | POLLWRNORM));
}

static int
cdev_no_mmap(struct cdev *dev __unused, vm_ooffset_t offset __unused,
    vm_paddr_t *paddr __unused, int nprot __unused,
    vm_memattr_t *memattr __unused)
{

	return (ENODEV);
}

static int
cdev_no_mmap_single(struct cdev *dev __unused, vm_ooffset_t *offset __unused,
    vm_size_t size __unused, struct vm_object **object __unused,
    int nprot __unused)
{

	return (ENODEV);
}

static void
cdev_prep_cdevsw(struct cdevsw *dsw)
{

	dev_lock();
	if ((dsw->d_flags & D_INIT) == 0) {
		if (dsw->d_open == NULL && dsw->d_fdopen == NULL)
			dsw->d_open = cdev_null_open;
		if (dsw->d_close == NULL)
			dsw->d_close = cdev_null_close;
		if (dsw->d_read == NULL)
			dsw->d_read = cdev_no_rw;
		if (dsw->d_write == NULL)
			dsw->d_write = cdev_no_rw;
		if (dsw->d_ioctl == NULL)
			dsw->d_ioctl = cdev_no_ioctl;
		if (dsw->d_poll == NULL)
			dsw->d_poll = cdev_no_poll;
		if (dsw->d_mmap == NULL)
			dsw->d_mmap = cdev_no_mmap;
		if (dsw->d_mmap_single == NULL)
			dsw->d_mmap_single = cdev_no_mmap_single;
		dsw->d_flags |= D_INIT;
	}
	dev_unlock();
}

/*
 * The fixed minor of the device with the name ("PREFIX/N" with N below the
 * number of fixed minors), or -1.
 */
static int
cdev_fixed_minor(const char *name)
{
	size_t len = strlen(cdev_fixed_prefix);
	char *end;
	long n;

	if (cdev_fixed_n == 0 || strncmp(name, cdev_fixed_prefix, len) != 0 ||
	    name[len] < '0' || name[len] > '9')
		return (-1);
	n = strtol(name + len, &end, 10);
	return (*end == '\0' && n < cdev_fixed_n ? (int)n : -1);
}

/* The lowest free minor after the fixed minors, or CDEV_NMINOR. */
static int
cdev_free_minor(void)
{
	int minor;

	for (minor = cdev_fixed_n; minor < CDEV_NMINOR; minor++)
		if (cdev_minor[minor] == NULL)
			break;
	return (minor);
}

/*
 * Keep the minors 0 to n-1 for the devices "PREFIX0" to "PREFIX(n-1)"
 * (prefix "drm/": drm/0 has minor 0). Call it before the first device.
 */
int
fbsdkpi_cdev_fixed_minors(const char *prefix, int n)
{
	int minor, error = 0;

	if (n <= 0 || n > CDEV_NMINOR / 2 ||
	    strlen(prefix) >= sizeof(cdev_fixed_prefix))
		return (EINVAL);
	dev_lock();
	for (minor = 0; minor < CDEV_NMINOR; minor++)
		if (cdev_minor[minor] != NULL)
			error = EBUSY;
	if (error == 0) {
		strlcpy(cdev_fixed_prefix, prefix, sizeof(cdev_fixed_prefix));
		cdev_fixed_n = n;
	}
	dev_unlock();
	return (error);
}

/* The name of the device of the minor (not of an alias), or NULL. */
const char *
fbsdkpi_cdev_minor_name(int minor)
{
	const char *name = NULL;

	dev_lock();
	if (minor >= 0 && minor < CDEV_NMINOR && cdev_minor[minor] != NULL &&
	    fbsdkpi_cdev_minor_locked(cdev_minor[minor]) == minor)
		name = cdev_minor[minor]->si_name;
	dev_unlock();
	return (name);
}

static int __printflike(3, 0)
make_dev_sv(struct make_dev_args *args, struct cdev **cdevp,
    const char *fmt, va_list ap)
{
	struct cdev_store *cs;
	struct cdev *dev, *d;
	int minor;

	cs = malloc(sizeof(*cs), M_CDEV, M_ZERO |
	    ((args->mda_flags & MAKEDEV_NOWAIT) != 0 ? M_NOWAIT : M_WAITOK));
	if (cs == NULL)
		return (ENOMEM);
	dev = &cs->dev;
	if (vsnprintf(dev->si_name, sizeof(dev->si_name), fmt, ap) >=
	    (int)sizeof(dev->si_name)) {
		free(dev, M_CDEV);
		return (ENAMETOOLONG);
	}
	cs->vnode.v_type = VCHR;
	cs->vnode.v_rdev = dev;
	cdev_prep_cdevsw(args->mda_devsw);
	dev->si_devsw = args->mda_devsw;
	dev->si_drv0 = args->mda_unit;
	dev->si_drv1 = args->mda_si_drv1;
	dev->si_drv2 = args->mda_si_drv2;
	dev->si_uid = args->mda_uid;
	dev->si_gid = args->mda_gid;
	dev->si_mode = args->mda_mode;
	dev->si_flags = SI_NAMED;
	dev->si_refcount = (args->mda_flags & MAKEDEV_REF) != 0 ? 2 : 1;
	dev_lock();
	d = cdev_by_name(dev->si_name);
	if ((minor = cdev_fixed_minor(dev->si_name)) < 0)
		minor = cdev_free_minor();
	if (d != NULL || minor == CDEV_NMINOR || cdev_minor[minor] != NULL) {
		dev_unlock();
		free(dev, M_CDEV);
		return (d != NULL ? EEXIST : ENOSPC);
	}
	cdev_minor[minor] = dev;
	LIST_INSERT_HEAD(&cdev_list, cs, link);
	LIST_INSERT_HEAD(&dev->si_devsw->d_devs, dev, si_list);
	cdev_gen++;
	dev_unlock();
	cdev_nodes_changed();
	*cdevp = dev;
	return (0);
}

int
make_dev_s(struct make_dev_args *args, struct cdev **cdevp,
    const char *fmt, ...)
{
	va_list ap;
	int error;

	va_start(ap, fmt);
	error = make_dev_sv(args, cdevp, fmt, ap);
	va_end(ap);
	return (error);
}

int
make_dev_p(int flags, struct cdev **cdevp, struct cdevsw *devsw,
    struct ucred *cr, uid_t uid, gid_t gid, int mode, const char *fmt, ...)
{
	struct make_dev_args args;
	va_list ap;
	int error;

	make_dev_args_init(&args);
	args.mda_flags = flags;
	args.mda_devsw = devsw;
	args.mda_cr = cr;
	args.mda_uid = uid;
	args.mda_gid = gid;
	args.mda_mode = mode;
	va_start(ap, fmt);
	error = make_dev_sv(&args, cdevp, fmt, ap);
	va_end(ap);
	return (error);
}

struct cdev *
make_dev(struct cdevsw *devsw, int unit, uid_t uid, gid_t gid, int mode,
    const char *fmt, ...)
{
	struct make_dev_args args;
	struct cdev *dev;
	va_list ap;
	int error;

	make_dev_args_init(&args);
	args.mda_devsw = devsw;
	args.mda_uid = uid;
	args.mda_gid = gid;
	args.mda_mode = mode;
	args.mda_unit = unit;
	va_start(ap, fmt);
	error = make_dev_sv(&args, &dev, fmt, ap);
	va_end(ap);
	return (error == 0 ? dev : NULL);
}

struct cdev *
make_dev_credf(int flags, struct cdevsw *devsw, int unit, struct ucred *cr,
    uid_t uid, gid_t gid, int mode, const char *fmt, ...)
{
	struct make_dev_args args;
	struct cdev *dev;
	va_list ap;
	int error;

	make_dev_args_init(&args);
	args.mda_flags = flags;
	args.mda_devsw = devsw;
	args.mda_cr = cr;
	args.mda_uid = uid;
	args.mda_gid = gid;
	args.mda_mode = mode;
	args.mda_unit = unit;
	va_start(ap, fmt);
	error = make_dev_sv(&args, &dev, fmt, ap);
	va_end(ap);
	return (error == 0 ? dev : NULL);
}

void
destroy_dev(struct cdev *dev)
{

	int minor;

	struct cdev_alias *a, *next;

	dev_lock();
	if ((dev->si_flags & SI_NAMED) != 0) {
		LIST_REMOVE(__containerof(dev, struct cdev_store, dev), link);
		LIST_REMOVE(dev, si_list);
		dev->si_flags &= ~SI_NAMED;
		for (minor = 0; minor < CDEV_NMINOR; minor++)
			if (cdev_minor[minor] == dev)
				cdev_minor[minor] = NULL;
		LIST_FOREACH_SAFE(a, &cdev_aliases, link, next)
			if (a->dev == dev) {
				LIST_REMOVE(a, link);
				free(a, M_CDEV);
			}
		cdev_gen++;
	}
	dev_unlock();
	cdev_nodes_changed();
	dev_rel(dev);
}

static int	make_dev_aliasv(struct cdev *pdev, const char *fmt, va_list ap)
		    __printflike(2, 0);

/* make_dev_alias(9) with the name from 'fmt' and 'ap': an error number. */
static int
make_dev_aliasv(struct cdev *pdev, const char *fmt, va_list ap)
{
	struct cdev_alias *a, *b;
	struct cdev *d;
	int minor, n;

	a = malloc(sizeof(*a), M_CDEV, M_WAITOK | M_ZERO);
	n = vsnprintf(a->name, sizeof(a->name), fmt, ap);
	if (n >= (int)sizeof(a->name)) {
		free(a, M_CDEV);
		return (ENAMETOOLONG);
	}
	a->dev = pdev;
	dev_lock();
	d = cdev_by_name(a->name);
	LIST_FOREACH(b, &cdev_aliases, link)
		if (strcmp(b->name, a->name) == 0)
			break;
	minor = cdev_free_minor();
	if (d != NULL || b != NULL || minor == CDEV_NMINOR ||
	    (pdev->si_flags & SI_NAMED) == 0) {
		dev_unlock();
		free(a, M_CDEV);
		return (d != NULL || b != NULL ? EEXIST :
		    minor == CDEV_NMINOR ? ENFILE : ENOENT);
	}
	a->minor = minor;
	cdev_minor[minor] = pdev;
	LIST_INSERT_HEAD(&cdev_aliases, a, link);
	cdev_gen++;
	dev_unlock();
	cdev_nodes_changed();
	return (0);
}

struct cdev *
make_dev_alias(struct cdev *pdev, const char *fmt, ...)
{
	va_list ap;
	int error;

	va_start(ap, fmt);
	error = make_dev_aliasv(pdev, fmt, ap);
	va_end(ap);
	return (error == 0 ? pdev : NULL);
}

/* make_dev_alias_p(9). The flags have no effect: the call can sleep. */
int
make_dev_alias_p(int flags __unused, struct cdev **cdev, struct cdev *pdev,
    const char *fmt, ...)
{
	va_list ap;
	int error;

	va_start(ap, fmt);
	error = make_dev_aliasv(pdev, fmt, ap);
	va_end(ap);
	*cdev = error == 0 ? pdev : NULL;
	return (error);
}

/* Tell the host part that the set of devices changed, after its start. */
static void
cdev_nodes_changed(void)
{

	if (cdev_host != NULL)
		cdev_host->nodes_changed();
}

int
fbsdkpi_cdev_nodes(char *buf, size_t len, unsigned int *gen)
{
	struct cdev_alias *a;
	struct cdev_store *cs;
	struct cdev *dev;
	size_t total = 0;
	int minor, n;

	dev_lock();
	LIST_FOREACH(cs, &cdev_list, link) {
		dev = &cs->dev;
		if ((dev->si_flags & SI_NAMED) == 0 ||
		    (minor = fbsdkpi_cdev_minor_locked(dev)) < 0)
			continue;
		n = snprintf(total < len ? buf + total : NULL,
		    total < len ? len - total : 0, "c %d %o %u %u %s\n", minor,
		    dev->si_mode & 07777, dev->si_uid, dev->si_gid,
		    dev->si_name);
		total += n;
	}
	LIST_FOREACH(a, &cdev_aliases, link) {
		n = snprintf(total < len ? buf + total : NULL,
		    total < len ? len - total : 0, "a %s %s\n", a->name,
		    a->dev->si_name);
		total += n;
	}
	*gen = cdev_gen;
	dev_unlock();
	return ((int)total);
}

/* The minor of the device or the alias with the name, or -1. */
int
fbsdkpi_cdev_name_minor(const char *name)
{
	struct cdev_alias *a;
	struct cdev *dev;
	int minor = -1;

	dev_lock();
	LIST_FOREACH(a, &cdev_aliases, link)
		if (strcmp(a->name, name) == 0) {
			minor = a->minor;
			break;
		}
	if (minor < 0 && (dev = cdev_by_name(name)) != NULL)
		for (minor = 0; minor < CDEV_NMINOR; minor++)
			if (cdev_minor[minor] == dev)
				break;
	dev_unlock();
	return (minor < CDEV_NMINOR ? minor : -1);
}

/* The number of a device: its first minor. */
dev_t
dev2udev(struct cdev *dev)
{
	int minor;

	if (dev == NULL)
		return (NODEV);
	minor = fbsdkpi_cdev_minor(dev);
	return (minor < 0 ? NODEV : (dev_t)minor);
}

/* The minor of a device, or -1, with dev_lock(). */
static int
fbsdkpi_cdev_minor_locked(struct cdev *dev)
{
	int minor;

	for (minor = 0; minor < CDEV_NMINOR; minor++)
		if (cdev_minor[minor] == dev)
			return (minor);
	return (-1);
}

/* The minor of a device, or -1. */
int
fbsdkpi_cdev_minor(struct cdev *dev)
{
	int minor;

	dev_lock();
	minor = fbsdkpi_cdev_minor_locked(dev);
	dev_unlock();
	return (minor);
}

/* The device with the name, with a reference; or NULL. */
struct cdev *
fbsdkpi_cdev_find(const char *name)
{
	struct cdev *dev;

	dev_lock();
	if ((dev = cdev_by_name(name)) != NULL)
		dev_refl(dev);
	dev_unlock();
	return (dev);
}

/*
 * Files.
 */
static MALLOC_DEFINE(M_CDEVFILE, "cdevfile", "open files of devices");

/* The open files, by minor (from CDEV_CLONE_BASE), with 'devmtx'. */
static struct file **cdev_files;
static int cdev_nfiles;

static int
badfo_readwrite(struct file *fp __unused, struct uio *uio __unused,
    struct ucred *active_cred __unused, int flags __unused,
    struct thread *td __unused)
{

	return (EBADF);
}

static int
badfo_ioctl(struct file *fp __unused, u_long com __unused, void *data __unused,
    struct ucred *active_cred __unused, struct thread *td __unused)
{

	return (EBADF);
}

static int
badfo_poll(struct file *fp __unused, int events __unused,
    struct ucred *active_cred __unused, struct thread *td __unused)
{

	return (0);
}

static int
badfo_close(struct file *fp __unused, struct thread *td __unused)
{

	return (0);
}

const struct fileops badfileops = {
	.fo_read = badfo_readwrite,
	.fo_write = badfo_readwrite,
	.fo_ioctl = badfo_ioctl,
	.fo_poll = badfo_poll,
	.fo_close = badfo_close,
};

void
finit(struct file *fp, u_int flag, short type, void *data,
    const struct fileops *ops)
{

	fp->f_data = data;
	fp->f_flag = flag;
	fp->f_type = type;
	atomic_store_rel_ptr((volatile uintptr_t *)&fp->f_ops, (uintptr_t)ops);
}

/* The private data of an open file (devfs_set_cdevpriv()). */
struct cdev_privdata {
	struct file	*cdpd_fp;
	void		*cdpd_data;
	void		(*cdpd_dtr)(void *);
};

int
devfs_get_cdevpriv(void **datap)
{
	struct file *fp = curthread->td_fpop;
	struct cdev_privdata *p;

	if (fp == NULL)
		return (EBADF);
	p = fp->f_cdevpriv;
	if (p == NULL)
		return (ENOENT);
	*datap = p->cdpd_data;
	return (0);
}

int
devfs_set_cdevpriv(void *priv, d_priv_dtor_t *dtr)
{
	struct file *fp = curthread->td_fpop;
	struct cdev_privdata *p;

	if (fp == NULL)
		return (ENOENT);
	p = malloc(sizeof(*p), M_CDEVFILE, M_WAITOK);
	p->cdpd_fp = fp;
	p->cdpd_data = priv;
	p->cdpd_dtr = dtr;
	dev_lock();
	if (fp->f_cdevpriv != NULL) {
		dev_unlock();
		free(p, M_CDEVFILE);
		return (EBUSY);
	}
	fp->f_cdevpriv = p;
	dev_unlock();
	return (0);
}

static void
cdevpriv_drop(struct file *fp)
{
	struct cdev_privdata *p;

	dev_lock();
	p = fp->f_cdevpriv;
	fp->f_cdevpriv = NULL;
	dev_unlock();
	if (p != NULL) {
		p->cdpd_dtr(p->cdpd_data);
		free(p, M_CDEVFILE);
	}
}

void
devfs_clear_cdevpriv(void)
{
	struct file *fp = curthread->td_fpop;

	if (fp != NULL)
		cdevpriv_drop(fp);
}

int
devfs_foreach_cdevpriv(struct cdev *dev, int (*cb)(void *data, void *arg),
    void *arg)
{
	struct cdev_privdata *p;
	struct file *fp;
	int i, error = 0;

	dev_lock();
	for (i = 0; i < cdev_nfiles && error == 0; i++) {
		fp = cdev_files[i];
		if (fp == NULL || fp->f_vnode == NULL ||
		    fp->f_vnode->v_rdev != dev)
			continue;
		p = fp->f_cdevpriv;
		if (p != NULL)
			error = cb(p->cdpd_data, arg);
	}
	dev_unlock();
	return (error);
}

/* The file operations of a device without d_fdopen(): the cdevsw. */
static int
devfs_read_f(struct file *fp, struct uio *uio, struct ucred *cred __unused,
    int flags __unused, struct thread *td __unused)
{
	struct cdev *dev = fp->f_data;

	return (dev->si_devsw->d_read(dev, uio, fp->f_flag & O_NONBLOCK));
}

static int
devfs_write_f(struct file *fp, struct uio *uio, struct ucred *cred __unused,
    int flags __unused, struct thread *td __unused)
{
	struct cdev *dev = fp->f_data;

	return (dev->si_devsw->d_write(dev, uio, fp->f_flag & O_NONBLOCK));
}

static int
devfs_ioctl_f(struct file *fp, u_long com, void *data,
    struct ucred *cred __unused, struct thread *td)
{
	struct cdev *dev = fp->f_data;
	int error;

	error = dev->si_devsw->d_ioctl(dev, com, data, fp->f_flag, td);
	/* As devfs: a driver need not know FIONBIO and FIOASYNC. */
	if (error == ENOTTY && (com == FIONBIO || com == FIOASYNC))
		error = 0;
	return (error);
}

static int
devfs_poll_f(struct file *fp, int events, struct ucred *cred __unused,
    struct thread *td)
{
	struct cdev *dev = fp->f_data;

	return (dev->si_devsw->d_poll(dev, events, td));
}

static int
devfs_close_f(struct file *fp, struct thread *td)
{
	struct cdev *dev = fp->f_data;
	int last;

	dev_lock();
	last = --dev->si_usecount == 0;
	dev_unlock();
	if (last || (dev->si_devsw->d_flags & D_TRACKCLOSE) != 0)
		return (dev->si_devsw->d_close(dev, fp->f_flag, S_IFCHR, td));
	return (0);
}

/* As vm_mmap_cdev(): d_mmap_single(), else the pager of d_mmap(). */
static int
devfs_mmap_f(struct file *fp, vm_map_t map, vm_offset_t *addr,
    vm_size_t size, vm_prot_t prot, vm_prot_t maxprot, int flags,
    vm_ooffset_t foff, struct thread *td)
{
	struct cdev *dev = fp->f_data;
	struct vm_object *object;
	int error;

	if ((flags & MAP_SHARED) == 0)
		return (EINVAL);
	if ((prot & VM_PROT_WRITE) != 0 && (fp->f_flag & FWRITE) == 0)
		return (EACCES);
	error = dev->si_devsw->d_mmap_single(dev, &foff, size, &object, prot);
	if (error == ENODEV) {
		if (dev->si_devsw->d_mmap == cdev_no_mmap)
			return (ENODEV);
		object = cdev_pager_allocate(dev, OBJT_DEVICE,
		    &fbsdkpi_old_dev_pager_ops, size, prot, foff,
		    td->td_ucred);
		error = object == NULL ? EINVAL : 0;
	}
	if (error != 0)
		return (error);
	error = vm_mmap_object(map, addr, size, prot, maxprot, flags, object,
	    foff, FALSE, td);
	if (error != 0)
		vm_object_deallocate(object);
	return (error);
}

static struct fileops devfs_ops_f = {
	.fo_read = devfs_read_f,
	.fo_write = devfs_write_f,
	.fo_ioctl = devfs_ioctl_f,
	.fo_poll = devfs_poll_f,
	.fo_close = devfs_close_f,
	.fo_mmap = devfs_mmap_f,
};

/*
 * The last reference of a file: close it. The file of a device has a
 * reference of the vnode of its device, and the device has a reference for
 * the file. A file of falloc_noinstall() has no vnode.
 */
int
_fdrop(struct file *fp, struct thread *td)
{
	struct file *fpop = td->td_fpop;
	struct vnode *vp = fp->f_vnode;
	int error;

	td->td_fpop = fp;
	error = fo_close(fp, td);
	cdevpriv_drop(fp);
	td->td_fpop = fpop;
	if (vp != NULL) {
		cdev_vnode_rele(vp);
		dev_rel(vp->v_rdev);
	}
	free(fp, M_CDEVFILE);
	return (error);
}

/* The open file of a minor, with a reference; or NULL. */
static struct file *
cdev_file(int minor)
{
	struct file *fp = NULL;
	int i = minor - CDEV_CLONE_BASE;

	dev_lock();
	if (i >= 0 && i < cdev_nfiles && cdev_files[i] != NULL) {
		fp = cdev_files[i];
		if (!fhold(fp))
			fp = NULL;
	}
	dev_unlock();
	return (fp);
}

/* Give the file a minor: the lowest free one. Give the minor or -1. */
static int
cdev_file_add(struct file *fp)
{
	struct file **n;
	int i, size;

	for (;;) {
		dev_lock();
		for (i = 0; i < cdev_nfiles; i++)
			if (cdev_files[i] == NULL) {
				cdev_files[i] = fp;
				dev_unlock();
				return (CDEV_CLONE_BASE + i);
			}
		size = cdev_nfiles;
		dev_unlock();
		n = malloc((size * 2 + 16) * sizeof(*n), M_CDEVFILE,
		    M_WAITOK | M_ZERO);
		dev_lock();
		if (cdev_nfiles == size) {
			if (size != 0)
				memcpy(n, cdev_files, size * sizeof(*n));
			free(cdev_files, M_CDEVFILE);
			cdev_files = n;
			cdev_nfiles = size * 2 + 16;
			n = NULL;
		}
		dev_unlock();
		free(n, M_CDEVFILE);
	}
}

/* Remove the minor of a file. Give the file, or NULL. */
static struct file *
cdev_file_remove(int minor)
{
	struct file *fp = NULL;
	int i = minor - CDEV_CLONE_BASE;

	dev_lock();
	if (i >= 0 && i < cdev_nfiles) {
		fp = cdev_files[i];
		cdev_files[i] = NULL;
	}
	dev_unlock();
	return (fp);
}

/*
 * The context of the copies of the thread (copyin(9), copyout(9)): the
 * grant of a read or write, or the user process of an ioctl. Without a
 * context, the "user" memory is in the process.
 */
struct cdev_copy {
	int	user;		/* ioctl: the user process; else -1 */
	int	endpt;		/* read, write: the owner of the grant */
	int	grant;
};

static __thread struct cdev_copy *cdev_copyctx;

/* The functions of the host part (fbsdkpi_cdev_init()). */

void
fbsdkpi_cdev_init(const struct fbsdkpi_cdev_host *host)
{

	cdev_host = host;
}

/* Give 1 and copy if the thread has a context, else give 0. */
int
fbsdkpi_cdev_copy(const void *uaddr, void *kaddr, unsigned long len, int to,
    int *error)
{
	struct cdev_copy *c = cdev_copyctx;

	if (c == NULL)
		return (0);
	if (c->user != -1)
		*error = cdev_host->copy_user(c->user, (uintptr_t)uaddr,
		    kaddr, len, to);
	else
		*error = cdev_host->copy_grant(c->endpt, c->grant,
		    (uintptr_t)uaddr, kaddr, len, to);
	return (1);
}

/*
 * File descriptors of the user process of an ioctl (dma-buf, sync_file).
 * A file of the driver that is not a device file (falloc_noinstall()) gets
 * a minor of its own, as an open file. finstall() then makes a file of that
 * minor in the user process (COPYFD_NEWCDEV of copyfd(2)): the requests of
 * the descriptor go to the file, and the last close of the descriptor
 * releases the reference of the descriptor. A file that can seek (a dma-buf)
 * gives VFS its size: lseek(2) with SEEK_END then gives the size, as
 * fo_seek() of the file does. fget() finds the file of a
 * descriptor by its minor (COPYFD_CDEVMINOR): the descriptor must be a file
 * of the device of the process.
 */

/* The user process of the ioctl of the thread, or -1. */
static int
cdev_user(void)
{
	struct cdev_copy *c = cdev_copyctx;

	return (c != NULL ? c->user : -1);
}

int
_falloc_noinstall(struct thread *td __unused, struct file **resultfp,
    u_int n)
{
	struct file *fp;

	fp = malloc(sizeof(*fp), M_CDEVFILE, M_WAITOK | M_ZERO);
	refcount_init(&fp->f_count, n);
	fp->f_ops = &badfileops;
	*resultfp = fp;
	return (0);
}

/* The size of a file that can seek (fo_seek() to the end), or 0. */
static off_t
cdev_file_size(struct file *fp)
{
	struct thread *td = curthread;
	off_t offset;

	if ((fp->f_ops->fo_flags & DFLAG_SEEKABLE) == 0 ||
	    fp->f_ops->fo_seek == NULL)
		return (0);
	offset = fp->f_offset;
	if (fp->f_ops->fo_seek(fp, 0, SEEK_END, td) != 0)
		return (0);
	fp->f_offset = offset;
	return (td->td_retval[0]);
}

/* Install the file with a new reference: give the descriptor. */
int
finstall(struct thread *td __unused, struct file *fp, int *resultfd,
    int flags, struct filecaps *fcaps __unused)
{
	int fd, minor, user = cdev_user();

	if (user == -1)
		return (EOPNOTSUPP);
	if (!fhold(fp))
		return (EBADF);
	minor = cdev_file_add(fp);
	fd = cdev_host->newfd(user, minor, (flags & O_CLOEXEC) != 0,
	    cdev_file_size(fp));
	if (fd < 0) {
		cdev_file_remove(minor);
		fdrop(fp, curthread);
		return (-fd);
	}
	*resultfd = fd;
	return (0);
}

/* A new file and its descriptor: the file has two references. */
int
falloc_caps(struct thread *td, struct file **resultfp, int *resultfd,
    int flags, struct filecaps *fcaps)
{
	struct file *fp;
	int error;

	if ((error = falloc_noinstall(td, &fp)) != 0)
		return (error);
	if ((error = finstall(td, fp, resultfd, flags, fcaps)) != 0) {
		fdrop(fp, td);
		return (error);
	}
	if (resultfp != NULL)
		*resultfp = fp;
	else
		fdrop(fp, td);
	return (0);
}

/* Close the descriptor of the user process. Its close drops the
 * reference of the descriptor.
 */
void
fdclose(struct thread *td __unused, struct file *fp __unused, int idx)
{
	int user = cdev_user();

	if (user != -1)
		(void)cdev_host->closefd(user, idx);
}

/* The file of a descriptor of the user process, with a reference. */
int
fget_unlocked(struct thread *td __unused, int fd,
    const cap_rights_t *needrightsp __unused, struct file **fpp)
{
	struct file *fp;
	int minor, user = cdev_user();

	if (user == -1)
		return (EBADF);
	if ((minor = cdev_host->fdminor(user, fd)) < 0 ||
	    (fp = cdev_file(minor)) == NULL)
		return (EBADF);
	*fpp = fp;
	return (0);
}

int
fget(struct thread *td, int fd, const cap_rights_t *rightsp,
    struct file **fpp)
{

	return (fget_unlocked(td, fd, rightsp, fpp));
}

/* The operations that a file type does not have (kern_descrip.c). */
int
invfo_rdwr(struct file *fp __unused, struct uio *uio __unused,
    struct ucred *active_cred __unused, int flags __unused,
    struct thread *td __unused)
{

	return (EOPNOTSUPP);
}

int
invfo_truncate(struct file *fp __unused, off_t length __unused,
    struct ucred *active_cred __unused, struct thread *td __unused)
{

	return (EINVAL);
}

int
invfo_kqfilter(struct file *fp __unused, struct knote *kn __unused)
{

	return (EINVAL);
}

int
invfo_chmod(struct file *fp __unused, mode_t mode __unused,
    struct ucred *active_cred __unused, struct thread *td __unused)
{

	return (EINVAL);
}

int
invfo_chown(struct file *fp __unused, uid_t uid __unused, gid_t gid __unused,
    struct ucred *active_cred __unused, struct thread *td __unused)
{

	return (EINVAL);
}

int
invfo_sendfile(struct file *fp __unused, int sockfd __unused,
    struct uio *hdr_uio __unused, struct uio *trl_uio __unused,
    off_t offset __unused, size_t nbytes __unused, off_t *sent __unused,
    int flags __unused, struct thread *td __unused)
{

	return (EINVAL);
}

static long
cdev_do_open(struct fbsdkpi_cdev_req *req, struct thread *td)
{
	struct cdevsw *dsw;
	struct cdev *dev = NULL;
	struct file *fp;
	int error, minor, fflags = 0;

	dev_lock();
	if (req->minor >= 0 && req->minor < CDEV_NMINOR &&
	    (dev = cdev_minor[req->minor]) != NULL)
		dev_refl(dev);
	dev_unlock();
	if (dev == NULL)
		return (-ENXIO);

	if (req->flags & FBSDKPI_CDEV_FREAD)
		fflags |= FREAD;
	if (req->flags & FBSDKPI_CDEV_FWRITE)
		fflags |= FWRITE;
	fp = malloc(sizeof(*fp), M_CDEVFILE, M_WAITOK | M_ZERO);
	refcount_init(&fp->f_count, 1);
	fp->f_flag = fflags;
	fp->f_ops = &badfileops;
	fp->f_vnode = cdev_vnode(dev);
	cdev_vnode_ref(fp->f_vnode);

	dsw = dev->si_devsw;
	dev_lock();
	dev->si_usecount++;
	dev_unlock();
	td->td_fpop = fp;
	if (dsw->d_fdopen != NULL)
		error = dsw->d_fdopen(dev, fflags, td, fp);
	else if (dsw->d_open != NULL)
		error = dsw->d_open(dev, fflags, S_IFCHR, td);
	else
		error = 0;
	/* As vn_open(): a d_fdopen() that sets the file operations gives
	 * ENXIO.
	 */
	if (error == ENXIO && fp->f_ops != &badfileops)
		error = 0;
	if (error == 0 && fp->f_ops == &badfileops)
		finit(fp, fflags, DTYPE_VNODE, dev, &devfs_ops_f);
	if (error != 0)
		cdevpriv_drop(fp);
	td->td_fpop = NULL;
	if (error != 0) {
		dev_lock();
		dev->si_usecount--;
		dev_unlock();
		cdev_vnode_rele(fp->f_vnode);
		free(fp, M_CDEVFILE);
		dev_rel(dev);
		return (-error);
	}
	minor = cdev_file_add(fp);
	return (minor);
}

static long
cdev_do_rw(struct fbsdkpi_cdev_req *req, struct thread *td, struct file *fp)
{
	struct cdev_copy copy = { -1, req->endpt, req->grant };
	struct iovec iov;
	struct uio uio;
	int error;

	/* The "user" address is the offset in the grant. */
	iov.iov_base = NULL;
	iov.iov_len = req->size;
	uio.uio_iov = &iov;
	uio.uio_iovcnt = 1;
	uio.uio_offset = req->pos;
	uio.uio_resid = req->size;
	uio.uio_segflg = UIO_USERSPACE;
	uio.uio_rw = req->type == FBSDKPI_CDEV_READ ? UIO_READ : UIO_WRITE;
	uio.uio_td = td;

	if (req->flags & FBSDKPI_CDEV_NONBLOCK)
		atomic_set_int(&fp->f_flag, FNONBLOCK);
	else
		atomic_clear_int(&fp->f_flag, FNONBLOCK);
	cdev_copyctx = &copy;
	if (uio.uio_rw == UIO_READ)
		error = fo_read(fp, &uio, NULL, FOF_OFFSET, td);
	else
		error = fo_write(fp, &uio, NULL, FOF_OFFSET, td);
	cdev_copyctx = NULL;
	/* As dofileread(): a transfer that was interrupted gives its
	 * count.
	 */
	if (error != 0 && uio.uio_resid != (ssize_t)req->size &&
	    (error == ERESTART || error == EINTR || error == EWOULDBLOCK))
		error = 0;
	if (error == ERESTART)
		error = EINTR;
	return (error != 0 ? -error : (long)(req->size - uio.uio_resid));
}

/* The change of the ioctl data from the ABI of MINIX-CS, or NULL. */
static void (*cdev_ioctl_abi)(unsigned long cmd, void *data);

void
fbsdkpi_cdev_ioctl_abi(void (*in)(unsigned long cmd, void *data))
{

	cdev_ioctl_abi = in;
}

/* The ioctls of the MINIX-CS part of the driver, or NULL. */
static int (*cdev_ioctl_hook)(const struct fileops *ops, void *f_data,
    unsigned long cmd, void *data);

void
fbsdkpi_cdev_ioctl_hook(int (*fn)(const struct fileops *ops, void *f_data,
    unsigned long cmd, void *data))
{

	cdev_ioctl_hook = fn;
}

static long
cdev_do_ioctl(struct fbsdkpi_cdev_req *req, struct thread *td, struct file *fp)
{
	struct cdev_copy copy = { req->user, -1, -1 };
	void *data;
	int error;

	data = malloc(MAX(req->size, sizeof(int)), M_CDEVFILE,
	    M_WAITOK | M_ZERO);
	error = 0;
	if (req->flags & FBSDKPI_CDEV_IN)
		error = cdev_host->copy_grant(req->endpt, req->grant, 0,
		    data, req->size, 0);
	if (error == 0 && (req->flags & FBSDKPI_CDEV_IN) &&
	    cdev_ioctl_abi != NULL)
		cdev_ioctl_abi(req->cmd, data);
	if (error == 0) {
		if (req->flags & FBSDKPI_CDEV_NONBLOCK)
			atomic_set_int(&fp->f_flag, FNONBLOCK);
		else
			atomic_clear_int(&fp->f_flag, FNONBLOCK);
		error = ENOIOCTL;
		if (cdev_ioctl_hook != NULL)
			error = cdev_ioctl_hook(fp->f_ops, fp->f_data,
			    req->cmd, data);
		if (error == ENOIOCTL) {
			cdev_copyctx = &copy;
			error = fo_ioctl(fp, req->cmd, data, NULL, td);
			cdev_copyctx = NULL;
		}
	}
	if (error == 0 && (req->flags & FBSDKPI_CDEV_OUT))
		error = cdev_host->copy_grant(req->endpt, req->grant, 0,
		    data, req->size, 1);
	free(data, M_CDEVFILE);
	if (error == ERESTART)
		error = EINTR;
	return (-error);
}

/* The mmap request of the thread (vm_mmap_object()). */
static __thread struct fbsdkpi_cdev_req *cdev_mmap_req;

int
fbsdkpi_cdev_mmap_result(int memobj, unsigned long long offset)
{
	struct fbsdkpi_cdev_req *req = cdev_mmap_req;
	int error;

	if (req == NULL)
		return (ENODEV);
	/* The mapping keeps the object also if the driver releases it. */
	if ((error = cdev_host->mmap_give(memobj, req->user)) != 0)
		return (error);
	req->memobj = memobj;
	req->memobj_offset = offset;
	cdev_mmap_req = NULL;
	return (0);
}

void	(*fbsdkpi_tty_drawn)(void);

/* The request of a user process that the thread runs. */
static __thread struct fbsdkpi_cdev_req *cdev_user_req;

int
fbsdkpi_cdev_user_map(int memobj, unsigned long long offset,
    unsigned long len, int prot, unsigned long *addr)
{
	struct fbsdkpi_cdev_req *req = cdev_user_req;

	if (req == NULL)
		return (ENODEV);
	return (cdev_host->user_map(memobj, req->user, offset, len, prot,
	    addr));
}

static long
cdev_do_mmap(struct fbsdkpi_cdev_req *req, struct thread *td, struct file *fp)
{
	vm_offset_t addr = 0;
	vm_prot_t prot = VM_PROT_READ;
	int error;

	if ((req->flags & FBSDKPI_CDEV_FREAD) == 0)
		return (-EACCES);
	if ((req->flags & FBSDKPI_CDEV_FWRITE) != 0)
		prot |= VM_PROT_WRITE;
	if (req->size == 0 || (req->pos & PAGE_MASK) != 0)
		return (-EINVAL);
	cdev_mmap_req = req;
	error = fo_mmap(fp, NULL, &addr, round_page(req->size), prot,
	    VM_PROT_ALL, MAP_SHARED, req->pos, td);
	/* The file operations must end in vm_mmap_object(). */
	if (error == 0 && cdev_mmap_req != NULL)
		error = ENODEV;
	cdev_mmap_req = NULL;
	return (-error);
}

/* The function that sets the credential of the thread, or NULL. */
static void (*cdev_cred)(int user);

void
fbsdkpi_cdev_cred(void (*set)(int user))
{

	cdev_cred = set;
}

/* Do a request for the file or the device of a minor. */
static long
cdev_run_file(struct fbsdkpi_cdev_req *req, struct thread *td)
{
	struct file *fp;
	long r;

	if (req->type == FBSDKPI_CDEV_OPEN)
		return (cdev_do_open(req, td));
	if (req->type == FBSDKPI_CDEV_CLOSE) {
		if ((fp = cdev_file_remove(req->minor)) == NULL)
			return (-EBADF);
		return (-fdrop(fp, td));
	}

	if ((fp = cdev_file(req->minor)) == NULL)
		return (-EBADF);
	td->td_fpop = fp;
	cdev_user_req = req;
	if (req->type == FBSDKPI_CDEV_IOCTL)
		r = cdev_do_ioctl(req, td, fp);
	else if (req->type == FBSDKPI_CDEV_MMAP)
		r = cdev_do_mmap(req, td, fp);
	else
		r = cdev_do_rw(req, td, fp);
	cdev_user_req = NULL;
	td->td_fpop = NULL;
	(void)fdrop(fp, td);
	return (r);
}

static long
cdev_run(struct fbsdkpi_cdev_req *req, struct thread *td)
{
	long r;

	if (req->type == FBSDKPI_CDEV_VMFAULT) {
		fbsdkpi_page_fault(req->minor, req->pos,
		    (req->flags & FBSDKPI_CDEV_FWRITE) != 0);
		return (0);
	}
	if (req->type == FBSDKPI_CDEV_VMUNMAP) {
		fbsdkpi_page_unmapped(req->minor);
		return (0);
	}
	if (req->type == FBSDKPI_CDEV_TTYDRAW) {
		if (fbsdkpi_tty_drawn != NULL)
			fbsdkpi_tty_drawn();
		return (0);
	}
	/* The close of the last file has no user. */
	if (cdev_cred != NULL && req->type != FBSDKPI_CDEV_CLOSE) {
		cdev_cred(req->user);
		r = cdev_run_file(req, td);
		cdev_cred(-1);
	} else
		r = cdev_run_file(req, td);
	return (r);
}

/*
 * The queue of the requests for the workers.
 */
static struct mtx cdev_qmtx;
MTX_SYSINIT(cdev_qmtx, &cdev_qmtx, "cdevq", MTX_DEF);
static struct cv cdev_qcv;
static struct fbsdkpi_cdev_req *cdev_qhead, **cdev_qtail = &cdev_qhead;
static int cdev_nworkers;

static void __dead2
cdev_worker(void *arg __unused)
{
	struct thread *td = curthread;
	struct fbsdkpi_cdev_req *req;

	for (;;) {
		mtx_lock(&cdev_qmtx);
		while ((req = cdev_qhead) == NULL)
			cv_wait(&cdev_qcv, &cdev_qmtx);
		if ((cdev_qhead = req->next) == NULL)
			cdev_qtail = &cdev_qhead;
		req->td = td;
		mtx_unlock(&cdev_qmtx);

		req->result = cdev_run(req, td);

		mtx_lock(&cdev_qmtx);
		req->td = NULL;
		fbsdkpi_thread_uninterrupt(td);
		mtx_unlock(&cdev_qmtx);
		cdev_host->done(req);
	}
}

/*
 * A worker of the receive pool: the host part receives the request in this
 * thread, and the thread runs it. The request goes on no queue, so no
 * other thread must wake up.
 */
static void __dead2
cdev_pool_worker(void *arg __unused)
{
	struct thread *td = curthread;
	struct fbsdkpi_cdev_req *req;

	for (;;) {
		req = cdev_host->pool_next();

		mtx_lock(&cdev_qmtx);
		req->td = td;
		mtx_unlock(&cdev_qmtx);

		req->result = cdev_run(req, td);

		mtx_lock(&cdev_qmtx);
		req->td = NULL;
		fbsdkpi_thread_uninterrupt(td);
		mtx_unlock(&cdev_qmtx);
		cdev_host->done(req);
	}
}

int
fbsdkpi_cdev_pool_start(int n)
{
	int i;

	for (i = 0; i < n; i++)
		if (kthread_add(cdev_pool_worker, NULL, NULL, NULL, 0, 0,
		    "cdevpool%d", i) != 0)
			break;
	return (i);
}

void
fbsdkpi_cdev_start(struct fbsdkpi_cdev_req *req)
{
	int error;

	mtx_lock(&cdev_qmtx);
	if (cdev_nworkers == 0)
		cv_init(&cdev_qcv, "cdevq");
	while (cdev_nworkers < CDEV_WORKERS) {
		error = kthread_add(cdev_worker, NULL, NULL, NULL, 0, 0,
		    "cdev%d", cdev_nworkers);
		if (error != 0) {
			if (cdev_nworkers == 0)
				panic("fbsdkpi_cdev_start: no worker: %d",
				    error);
			break;
		}
		cdev_nworkers++;
	}
	req->next = NULL;
	*cdev_qtail = req;
	cdev_qtail = &req->next;
	cv_signal(&cdev_qcv);
	mtx_unlock(&cdev_qmtx);
}

int
fbsdkpi_cdev_cancel(struct fbsdkpi_cdev_req *req)
{
	struct fbsdkpi_cdev_req **pp;

	mtx_lock(&cdev_qmtx);
	for (pp = &cdev_qhead; *pp != NULL; pp = &(*pp)->next)
		if (*pp == req) {
			if ((*pp = req->next) == NULL)
				cdev_qtail = pp;
			mtx_unlock(&cdev_qmtx);
			return (1);
		}
	if (req->td != NULL)
		fbsdkpi_thread_interrupt(req->td);
	mtx_unlock(&cdev_qmtx);
	return (0);
}

/*
 * select(2): poll the file on the leader. selrecord() during the poll
 * records the selinfo with the minor of the file; selwakeup() of the
 * selinfo tells the host part.
 */
struct cdev_sel {
	struct selinfo	*sip;
	int		 minor;
};

static struct mtx cdev_selmtx;
MTX_SYSINIT(cdev_selmtx, &cdev_selmtx, "cdevsel", MTX_DEF);
static struct cdev_sel *cdev_sels;
static int cdev_nsels, cdev_maxsels;
static __thread int cdev_poll_minor = -1;

void
selrecord(struct thread *td __unused, struct selinfo *sip)
{
	struct cdev_sel *n;
	int i, minor = cdev_poll_minor;

	if (minor == -1)
		return;
	mtx_lock(&cdev_selmtx);
	for (i = 0; i < cdev_nsels; i++)
		if (cdev_sels[i].sip == sip && cdev_sels[i].minor == minor) {
			mtx_unlock(&cdev_selmtx);
			return;
		}
	if (cdev_nsels == cdev_maxsels) {
		n = malloc((cdev_maxsels * 2 + 8) * sizeof(*n), M_CDEVFILE,
		    M_NOWAIT);
		if (n == NULL) {
			mtx_unlock(&cdev_selmtx);
			/* No record: the select can end now. */
			cdev_host->selwake(minor);
			return;
		}
		if (cdev_nsels != 0)
			memcpy(n, cdev_sels, cdev_nsels * sizeof(*n));
		free(cdev_sels, M_CDEVFILE);
		cdev_sels = n;
		cdev_maxsels = cdev_maxsels * 2 + 8;
	}
	cdev_sels[cdev_nsels].sip = sip;
	cdev_sels[cdev_nsels].minor = minor;
	cdev_nsels++;
	mtx_unlock(&cdev_selmtx);
}

void
selwakeup(struct selinfo *sip)
{
	int i;

	mtx_lock(&cdev_selmtx);
	for (i = 0; i < cdev_nsels; i++)
		if (cdev_sels[i].sip == sip) {
			cdev_host->selwake(cdev_sels[i].minor);
			cdev_sels[i--] = cdev_sels[--cdev_nsels];
		}
	mtx_unlock(&cdev_selmtx);
}

void
selwakeuppri(struct selinfo *sip, int pri __unused)
{

	selwakeup(sip);
}

void
seldrain(struct selinfo *sip)
{

	selwakeup(sip);
}

/*
 * Lists of knotes. The shim has no kqueue: no file gets a kevent filter
 * (fo_kqfilter), thus the lists stay empty and knote() has nothing to
 * activate. The drivers make their lists (for example for the Linux files
 * of LinuxKPI) and call knote() for their events.
 */
static struct mtx knlist_lock;
MTX_SYSINIT(knlist_lock, &knlist_lock, "knlist", MTX_DEF);

static void
knlist_mtx_lock(void *arg)
{

	mtx_lock((struct mtx *)arg);
}

static void
knlist_mtx_unlock(void *arg)
{

	mtx_unlock((struct mtx *)arg);
}

static void
knlist_mtx_assert_lock(void *arg, int what)
{

	if (what == LA_LOCKED)
		mtx_assert((struct mtx *)arg, MA_OWNED);
	else
		mtx_assert((struct mtx *)arg, MA_NOTOWNED);
}

void
knlist_init(struct knlist *knl, void *lock, void (*kl_lock)(void *),
    void (*kl_unlock)(void *), void (*kl_assert_lock)(void *, int))
{

	knl->kl_lockarg = lock != NULL ? lock : &knlist_lock;
	knl->kl_lock = kl_lock != NULL ? kl_lock : knlist_mtx_lock;
	knl->kl_unlock = kl_unlock != NULL ? kl_unlock : knlist_mtx_unlock;
	knl->kl_assert_lock = kl_assert_lock != NULL ? kl_assert_lock :
	    knlist_mtx_assert_lock;
	knl->kl_autodestroy = 0;
	SLIST_INIT(&knl->kl_list);
}

void
knlist_init_mtx(struct knlist *knl, struct mtx *lock)
{

	knlist_init(knl, lock, NULL, NULL, NULL);
}

/*
 * The shim has no SIGIO: no file gets an owner (fsetown()), thus there is
 * nothing to remove.
 */
void
funsetown(struct sigio **sigiop)
{

	KASSERT(*sigiop == NULL, ("funsetown: a file with an owner"));
}

void
knote(struct knlist *list, long hint __unused, int lockflags __unused)
{

	if (list != NULL)
		KASSERT(SLIST_EMPTY(&list->kl_list),
		    ("knote: a knote without a kqueue"));
}

int
fbsdkpi_cdev_poll(int minor, int ops, int record)
{
	struct thread *td = curthread;
	struct file *fp;
	int events = 0, revents, ready = 0;

	if ((fp = cdev_file(minor)) == NULL)
		return (-EBADF);
	if (ops & FBSDKPI_CDEV_OP_RD)
		events |= POLLIN | POLLRDNORM;
	if (ops & FBSDKPI_CDEV_OP_WR)
		events |= POLLOUT | POLLWRNORM;
	if (ops & FBSDKPI_CDEV_OP_ERR)
		events |= POLLPRI | POLLRDBAND;
	td->td_fpop = fp;
	cdev_poll_minor = record ? minor : -1;
	revents = fo_poll(fp, events, NULL, td);
	cdev_poll_minor = -1;
	td->td_fpop = NULL;
	(void)fdrop(fp, td);

	/* A hang-up or an error ends a read and a write. */
	if (revents & (POLLHUP | POLLERR | POLLNVAL))
		revents |= events & (POLLIN | POLLRDNORM | POLLOUT |
		    POLLWRNORM);
	if (revents & (POLLIN | POLLRDNORM))
		ready |= ops & FBSDKPI_CDEV_OP_RD;
	if (revents & (POLLOUT | POLLWRNORM))
		ready |= ops & FBSDKPI_CDEV_OP_WR;
	if (revents & (POLLPRI | POLLRDBAND | POLLERR))
		ready |= ops & FBSDKPI_CDEV_OP_ERR;
	return (ready);
}
