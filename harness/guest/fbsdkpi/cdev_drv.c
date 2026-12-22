/*
 * A FreeBSD character driver for the test of the character devices of the
 * FreeBSD driver shim (docs/device-model.md, L4). It makes the device
 * "fbtest" with make_dev(9). The device is a FIFO: write(2) puts data in
 * a buffer and read(2) takes it out; a read waits for data (an
 * interruptible sleep). Each open has its own ID (devfs_set_cdevpriv()).
 * poll(2) tells when there is data. The ioctl commands are in
 * cdev_test.h.
 *
 * Before "fbtest", the driver makes FBT_MANY devices "fbtest/N", thus the
 * minor of "fbtest" is above 256, and the alias "fbtest-alias" of
 * "fbtest" (make_dev_alias(9)). The DRM core makes 256 devices (all the
 * minors of the DRM major) at its start. Each device must be in the list
 * of the devices of its cdevsw (d_devs): LinuxKPI finds the devices of a
 * Linux major there (linux_find_cdev()).
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/fcntl.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/poll.h>
#include <sys/proc.h>
#include <sys/selinfo.h>
#include <sys/uio.h>

#include "cdev_test.h"

static MALLOC_DEFINE(M_FBT, "fbt", "test character driver");

static struct mtx fbt_mtx;
MTX_SYSINIT(fbt_mtx, &fbt_mtx, "fbt", MTX_DEF);
static char fbt_buf[FBT_FIFO];
static size_t fbt_len;
static struct selinfo fbt_sel;
static struct fbt_stats fbt_stats;
static int fbt_next_id = 1;

struct cdev *fbt_dev;

struct fbt_priv {
	int	id;
};

static void
fbt_dtor(void *data)
{
	struct fbt_priv *p = data;

	mtx_lock(&fbt_mtx);
	fbt_stats.dtors++;
	mtx_unlock(&fbt_mtx);
	free(p, M_FBT);
}

static int
fbt_open(struct cdev *dev, int oflags, int devtype, struct thread *td)
{
	struct fbt_priv *p;
	int error;

	p = malloc(sizeof(*p), M_FBT, M_WAITOK | M_ZERO);
	mtx_lock(&fbt_mtx);
	p->id = fbt_next_id++;
	fbt_stats.d_opens++;
	mtx_unlock(&fbt_mtx);
	if ((error = devfs_set_cdevpriv(p, fbt_dtor)) != 0)
		free(p, M_FBT);
	return (error);
}

static int
fbt_close(struct cdev *dev, int fflag, int devtype, struct thread *td)
{

	mtx_lock(&fbt_mtx);
	fbt_stats.d_closes++;
	mtx_unlock(&fbt_mtx);
	return (0);
}

static int
fbt_read(struct cdev *dev, struct uio *uio, int ioflag)
{
	char tmp[FBT_FIFO];
	size_t n;
	int error;

	mtx_lock(&fbt_mtx);
	while (fbt_len == 0) {
		if (ioflag & O_NONBLOCK) {
			mtx_unlock(&fbt_mtx);
			return (EWOULDBLOCK);
		}
		error = msleep(fbt_buf, &fbt_mtx, PCATCH, "fbtrd", 0);
		if (error != 0) {
			fbt_stats.interrupted++;
			mtx_unlock(&fbt_mtx);
			return (error);
		}
	}
	n = MIN(fbt_len, (size_t)uio->uio_resid);
	memcpy(tmp, fbt_buf, n);
	memmove(fbt_buf, fbt_buf + n, fbt_len - n);
	fbt_len -= n;
	mtx_unlock(&fbt_mtx);
	return (uiomove(tmp, n, uio));
}

static int
fbt_write(struct cdev *dev, struct uio *uio, int ioflag)
{
	char tmp[FBT_FIFO];
	size_t n;
	int error;

	n = MIN((size_t)uio->uio_resid, sizeof(tmp));
	if ((error = uiomove(tmp, n, uio)) != 0)
		return (error);
	mtx_lock(&fbt_mtx);
	if (fbt_len + n > sizeof(fbt_buf)) {
		mtx_unlock(&fbt_mtx);
		return (ENOSPC);
	}
	memcpy(fbt_buf + fbt_len, tmp, n);
	fbt_len += n;
	wakeup(fbt_buf);
	mtx_unlock(&fbt_mtx);
	selwakeup(&fbt_sel);
	return (0);
}

/* The CPU of the calling thread (cdev_main.c). */
int fbt_cpu(void);

static int
fbt_ioctl(struct cdev *dev, u_long cmd, caddr_t data, int fflag,
    struct thread *td)
{
	struct fbt_priv *p;
	struct fbt_ptr *ptr;
	struct fbt_str *str;
	char *tmp;
	int error, i;

	if ((error = devfs_get_cdevpriv((void **)&p)) != 0)
		return (error);
	switch (cmd) {
	case FBT_GETID:
		*(int *)data = p->id;
		return (0);
	case FBT_STATS:
		mtx_lock(&fbt_mtx);
		*(struct fbt_stats *)data = fbt_stats;
		mtx_unlock(&fbt_mtx);
		return (0);
	case FBT_ADD:
		*(int *)data += 1000;
		return (0);
	case FBT_THREAD:
		strlcpy(((struct fbt_thread *)data)->name, td->td_name,
		    sizeof(((struct fbt_thread *)data)->name));
		((struct fbt_thread *)data)->cpu = fbt_cpu();
		return (0);
	case FBT_SPIN:
		for (i = 0; i < *(int *)data; i++)
			__asm volatile("" ::: "memory");
		return (0);
	case FBT_PTR:
		ptr = (struct fbt_ptr *)data;
		if (ptr->len < sizeof(FBT_PTR_TEXT))
			return (EINVAL);
		return (copyout(FBT_PTR_TEXT, ptr->buf,
		    sizeof(FBT_PTR_TEXT)));
	case FBT_STR:
		str = (struct fbt_str *)data;
		if (str->max == 0 || str->max > FBT_FIFO)
			return (EINVAL);
		tmp = malloc(FBT_FIFO, M_FBT, M_WAITOK | M_ZERO);
		str->done = 0;
		str->error = copyinstr(str->str, tmp, str->max, &str->done);
		strlcpy(str->text, tmp, MIN(sizeof(str->text), str->max + 1));
		free(tmp, M_FBT);
		return (0);
	default:
		return (ENOTTY);
	}
}

static int
fbt_poll(struct cdev *dev, int events, struct thread *td)
{
	int revents;

	revents = events & (POLLOUT | POLLWRNORM);
	mtx_lock(&fbt_mtx);
	if (fbt_len != 0)
		revents |= events & (POLLIN | POLLRDNORM);
	else if (events & (POLLIN | POLLRDNORM))
		selrecord(td, &fbt_sel);
	mtx_unlock(&fbt_mtx);
	return (revents);
}

static struct cdevsw fbt_cdevsw = {
	.d_version =	D_VERSION,
	.d_name =	"fbtest",
	.d_open =	fbt_open,
	.d_close =	fbt_close,
	.d_read =	fbt_read,
	.d_write =	fbt_write,
	.d_ioctl =	fbt_ioctl,
	.d_poll =	fbt_poll,
};

int fbt_many;		/* the devices "fbtest/N" that make_dev() made */
int fbt_alias;		/* 1 if make_dev_alias() gave the device */
int fbt_listed;		/* the devices in the list of the cdevsw */
int fbt_listed_dev;	/* 1 if "fbtest" is in that list */

static void
fbt_init(void *arg __unused)
{
	struct cdev *dev;
	int i;

	for (i = 0; i < FBT_MANY; i++) {
		dev = make_dev(&fbt_cdevsw, 0, UID_ROOT, GID_WHEEL, 0666,
		    "fbtest/%d", i);
		if (dev == NULL)
			break;
		fbt_many++;
	}
	fbt_dev = make_dev(&fbt_cdevsw, 0, UID_ROOT, GID_WHEEL, 0666,
	    "fbtest");
	if (fbt_dev != NULL)
		fbt_alias = make_dev_alias(fbt_dev, "fbtest-alias") == fbt_dev;
	dev_lock();
	LIST_FOREACH(dev, &fbt_cdevsw.d_devs, si_list) {
		fbt_listed++;
		if (dev == fbt_dev)
			fbt_listed_dev = 1;
	}
	dev_unlock();
}
SYSINIT(fbt, SI_SUB_DRIVERS, SI_ORDER_ANY, fbt_init, NULL);
