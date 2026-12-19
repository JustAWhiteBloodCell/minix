/*
 * Character devices: make_dev(9) and destroy_dev(9).
 *
 * The shim keeps the devices of the process in a list (by name). The
 * devices are not in /dev yet: a later part of the shim gives them to the
 * VFS. A device stays in the list until destroy_dev() and its last
 * reference (dev_rel()) go.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/queue.h>

#include <sys/stdarg.h>

#include "include/fbsdkpi.h"

static MALLOC_DEFINE(M_CDEV, "cdev", "character devices");

static struct mtx devmtx;
MTX_SYSINIT(devmtx, &devmtx, "cdev", MTX_DEF);
static LIST_HEAD(, cdev) cdev_list = LIST_HEAD_INITIALIZER(cdev_list);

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

static int __printflike(3, 0)
make_dev_sv(struct make_dev_args *args, struct cdev **cdevp,
    const char *fmt, va_list ap)
{
	struct cdev *dev, *d;

	dev = malloc(sizeof(*dev), M_CDEV, M_ZERO |
	    ((args->mda_flags & MAKEDEV_NOWAIT) != 0 ? M_NOWAIT : M_WAITOK));
	if (dev == NULL)
		return (ENOMEM);
	if (vsnprintf(dev->si_name, sizeof(dev->si_name), fmt, ap) >=
	    (int)sizeof(dev->si_name)) {
		free(dev, M_CDEV);
		return (ENAMETOOLONG);
	}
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
	LIST_FOREACH(d, &cdev_list, si_list)
		if (strcmp(d->si_name, dev->si_name) == 0)
			break;
	if (d != NULL) {
		dev_unlock();
		free(dev, M_CDEV);
		return (EEXIST);
	}
	LIST_INSERT_HEAD(&cdev_list, dev, si_list);
	dev_unlock();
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

	dev_lock();
	if ((dev->si_flags & SI_NAMED) != 0) {
		LIST_REMOVE(dev, si_list);
		dev->si_flags &= ~SI_NAMED;
	}
	dev_unlock();
	dev_rel(dev);
}

/* The device with the name, with a reference; or NULL. */
struct cdev *
fbsdkpi_cdev_find(const char *name)
{
	struct cdev *dev;

	dev_lock();
	LIST_FOREACH(dev, &cdev_list, si_list)
		if (strcmp(dev->si_name, name) == 0) {
			dev_refl(dev);
			break;
		}
	dev_unlock();
	return (dev);
}
