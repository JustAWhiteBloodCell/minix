/*
 * The files of the NetBSD kernel programming interface: the requests of
 * VFS (libchardriver) for the devices of a cdevsw and for the cloned
 * files of fd_clone(), the data of the requests (uiomove), the
 * credentials of the callers, and select.
 *
 * A NetBSD driver that clones its files (fd_clone) gets for each open a
 * new minor number from NBKPI_CLONE_MIN to NBKPI_CLONE_MAX. VFS sends the
 * next requests of the file with that minor number (CDEV_CLONED).
 */
#include <nbkpi.h>

#include "nbkpi_int.h"

static const struct cdevsw *cdevsw;
static struct file *files[NBKPI_CLONE_MAX + 1];

/* ------------------------------------------------------------------ */
/* Credentials                                                        */

static kauth_cred_t
cred_alloc(endpoint_t endpt, pid_t *pidp)
{
	kauth_cred_t cred;
	pid_t pid;

	cred = kmem_zalloc(sizeof(*cred), KM_SLEEP);
	cred->cr_refs = 1;
	pid = getepinfo(endpt, &cred->cr_euid, &cred->cr_egid);
	if (pidp != NULL)
		*pidp = pid > 0 ? pid : 0;
	return cred;
}

/* The credentials of the caller of the request of the current thread. */
kauth_cred_t
kauth_cred_get(void)
{
	lwp_t *l = curlwp;

	if (l->l_cred == NULL)
		l->l_cred = cred_alloc(l->l_endpt, &l->l_proc->p_pid);
	return l->l_cred;
}

void
kauth_cred_hold(kauth_cred_t cred)
{
	cred->cr_refs++;
}

void
kauth_cred_free(kauth_cred_t cred)
{
	KASSERT(cred->cr_refs > 0);
	if (--cred->cr_refs == 0)
		kmem_free(cred, sizeof(*cred));
}

uid_t
kauth_cred_geteuid(kauth_cred_t cred)
{
	return cred->cr_euid;
}

gid_t
kauth_cred_getegid(kauth_cred_t cred)
{
	return cred->cr_egid;
}

/* Begin and end the work of a request of VFS in the current thread. */
static lwp_t *
request_begin(endpoint_t endpt, devminor_t minor, cdev_id_t id)
{
	lwp_t *l = curlwp;

	l->l_endpt = endpt;
	l->l_minor = minor;
	l->l_id = id;
	l->l_cred = NULL;
	l->l_proc->p_pid = 0;
	return l;
}

static void
request_end(lwp_t *l)
{
	if (l->l_cred != NULL) {
		kauth_cred_free(l->l_cred);
		l->l_cred = NULL;
	}
	l->l_endpt = NONE;
	l->l_selops = 0;
}

/* ------------------------------------------------------------------ */
/* Files                                                              */

int
fd_allocfile(struct file **fpp, int *fdp)
{
	struct file *fp;
	devminor_t minor;

	for (minor = NBKPI_CLONE_MIN; minor <= NBKPI_CLONE_MAX; minor++)
		if (files[minor] == NULL)
			break;
	if (minor > NBKPI_CLONE_MAX)
		return ENFILE;
	fp = kmem_zalloc(sizeof(*fp), KM_SLEEP);
	fp->f_minor = minor;
	fp->f_cred = kauth_cred_get();
	kauth_cred_hold(fp->f_cred);
	files[minor] = fp;
	*fpp = fp;
	*fdp = minor;
	return 0;
}

static void
fd_free(struct file *fp)
{
	files[fp->f_minor] = NULL;
	kauth_cred_free(fp->f_cred);
	kmem_free(fp, sizeof(*fp));
}

/*
 * Give the new file to the open request. The open request returns its
 * minor number to VFS.
 */
int
fd_clone(struct file *fp, int fd, int flag, const struct fileops *fops,
    void *data)
{
	(void)fd;
	fp->f_flag = flag & FMASK;
	fp->f_ops = fops;
	fp->f_data = data;
	fp->f_open = true;
	curlwp->l_file = fp;
	return EMOVEFD;
}

void
fd_abort(struct proc *p, struct file *fp, int fd)
{
	(void)p; (void)fd;
	if (fp != NULL)
		fd_free(fp);
}

int
fnullop_fcntl(struct file *fp, u_int cmd, void *data)
{
	(void)fp; (void)cmd; (void)data;
	return 0;
}

void
fnullop_restart(struct file *fp)
{
	(void)fp;
}

static struct file *
file_get(devminor_t minor)
{
	if (minor < NBKPI_CLONE_MIN || minor > NBKPI_CLONE_MAX)
		return NULL;
	return files[minor] != NULL && files[minor]->f_open ?
	    files[minor] : NULL;
}

/* ------------------------------------------------------------------ */
/* Data of the requests                                               */

int
uiomove(void *buf, size_t n, struct uio *uio)
{
	int r;

	if (n > uio->uio_resid)
		n = uio->uio_resid;
	if (n == 0)
		return 0;
	if (uio->uio_rw == UIO_READ)
		r = sys_safecopyto(uio->uio_endpt, uio->uio_grant,
		    uio->uio_goffset, (vir_bytes)buf, n);
	else
		r = sys_safecopyfrom(uio->uio_endpt, uio->uio_grant,
		    uio->uio_goffset, (vir_bytes)buf, n);
	if (r != OK)
		return r;
	uio->uio_goffset += n;
	uio->uio_resid -= n;
	uio->uio_offset += n;
	return 0;
}

/* ------------------------------------------------------------------ */
/* Select                                                             */

/* A select request that waits for an event of a file. */
struct nbkpi_selwait {
	endpoint_t	sw_endpt;
	devminor_t	sw_minor;
	unsigned int	sw_ops;
	struct nbkpi_selwait *sw_next;
};

/* The select requests to poll again in the soft interrupt thread. */
static struct nbkpi_selwait *repolls;

void
selinit(struct selinfo *sip)
{
	sip->sel_waits = NULL;
}

void
seldestroy(struct selinfo *sip)
{
	struct nbkpi_selwait *sw;

	while ((sw = sip->sel_waits) != NULL) {
		sip->sel_waits = sw->sw_next;
		kmem_free(sw, sizeof(*sw));
	}
}

/* A select request of l found no event: wait for one on sip. */
void
selrecord(lwp_t *l, struct selinfo *sip)
{
	struct nbkpi_selwait *sw;

	if (!(l->l_selops & CDEV_NOTIFY))
		return;
	for (sw = sip->sel_waits; sw != NULL; sw = sw->sw_next) {
		if (sw->sw_endpt == l->l_endpt && sw->sw_minor == l->l_minor) {
			sw->sw_ops |= l->l_selops & ~CDEV_NOTIFY;
			return;
		}
	}
	sw = kmem_alloc(sizeof(*sw), KM_SLEEP);
	sw->sw_endpt = l->l_endpt;
	sw->sw_minor = l->l_minor;
	sw->sw_ops = l->l_selops & ~CDEV_NOTIFY;
	sw->sw_next = sip->sel_waits;
	sip->sel_waits = sw;
}

static int
ops_to_events(unsigned int ops)
{
	int events = 0;

	if (ops & CDEV_OP_RD)
		events |= POLLIN | POLLRDNORM;
	if (ops & CDEV_OP_WR)
		events |= POLLOUT | POLLWRNORM;
	if (ops & CDEV_OP_ERR)
		events |= POLLPRI | POLLRDBAND;
	return events;
}

static unsigned int
events_to_ops(int revents)
{
	unsigned int ops = 0;

	if (revents & (POLLIN | POLLRDNORM | POLLHUP))
		ops |= CDEV_OP_RD;
	if (revents & (POLLOUT | POLLWRNORM))
		ops |= CDEV_OP_WR;
	if (revents & (POLLPRI | POLLRDBAND | POLLERR | POLLNVAL))
		ops |= CDEV_OP_ERR;
	return ops;
}

/* Poll the file of a select request. Return the operations that are ready. */
static unsigned int
select_poll(struct file *fp, unsigned int ops)
{
	return events_to_ops(fp->f_ops->fo_poll(fp, ops_to_events(ops))) &
	    ops;
}

/*
 * Poll the files of the select requests that an event can make ready, in
 * the soft interrupt thread. selnotify() is called with the locks of the
 * driver, thus it cannot poll.
 */
static void
repoll(void)
{
	struct nbkpi_selwait *sw;
	struct file *fp;
	unsigned int ready;
	lwp_t *l;

	while ((sw = repolls) != NULL) {
		repolls = sw->sw_next;
		if ((fp = file_get(sw->sw_minor)) != NULL) {
			l = request_begin(sw->sw_endpt, sw->sw_minor, 0);
			l->l_selops = sw->sw_ops | CDEV_NOTIFY;
			ready = select_poll(fp, sw->sw_ops);
			request_end(l);
			if (ready != 0)
				chardriver_reply_select(sw->sw_endpt,
				    sw->sw_minor, ready);
		}
		kmem_free(sw, sizeof(*sw));
	}
}

void
selnotify(struct selinfo *sip, int events, long hint)
{
	struct nbkpi_selwait *sw;

	(void)events; (void)hint;
	if (sip->sel_waits == NULL)
		return;
	for (sw = sip->sel_waits; sw->sw_next != NULL; sw = sw->sw_next)
		;
	sw->sw_next = repolls;
	repolls = sip->sel_waits;
	sip->sel_waits = NULL;
	nbkpi_defer(repoll);
}

/* ------------------------------------------------------------------ */
/* The requests of VFS                                                */

static int
nb_open(devminor_t minor, int access, endpoint_t user_endpt)
{
	lwp_t *l = request_begin(user_endpt, minor, 0);
	int flags = 0, error;

	if (access & CDEV_R_BIT)
		flags |= FREAD;
	if (access & CDEV_W_BIT)
		flags |= FWRITE;
	l->l_file = NULL;
	error = cdevsw->d_open(makedev(0, minor), flags, S_IFCHR, l);
	if (error == EMOVEFD) {
		KASSERT(l->l_file != NULL);
		error = CDEV_CLONED | l->l_file->f_minor;
	}
	request_end(l);
	return error;
}

static int
nb_close(devminor_t minor)
{
	lwp_t *l = request_begin(NONE, minor, 0);
	struct file *fp;
	int error;

	if ((fp = file_get(minor)) != NULL) {
		error = fp->f_ops->fo_close(fp);
		fd_free(fp);
	} else if (minor < NBKPI_CLONE_MIN && cdevsw->d_close != NULL) {
		error = cdevsw->d_close(makedev(0, minor), 0, S_IFCHR, l);
	} else {
		error = ENXIO;
	}
	request_end(l);
	return error;
}

/*
 * A read or a write. As in NetBSD, a transfer that a signal or a
 * nonblocking file stops after some bytes gives the count of the bytes.
 */
static ssize_t
nb_rw(devminor_t minor, u64_t position, endpoint_t endpt,
    cp_grant_id_t grant, size_t size, int flags, cdev_id_t id,
    enum uio_rw rw)
{
	lwp_t *l = request_begin(endpt, minor, id);
	struct file *fp;
	struct uio uio;
	off_t off = position;
	u_int fflag;
	int error;

	if ((fp = file_get(minor)) == NULL) {
		request_end(l);
		return ENXIO;
	}
	memset(&uio, 0, sizeof(uio));
	uio.uio_endpt = endpt;
	uio.uio_grant = grant;
	uio.uio_resid = size;
	uio.uio_offset = off;
	uio.uio_rw = rw;
	fflag = fp->f_flag;
	if (flags & CDEV_NONBLOCK)
		fp->f_flag |= O_NONBLOCK;
	if (rw == UIO_READ)
		error = fp->f_ops->fo_read(fp, &off, &uio, fp->f_cred, 0);
	else
		error = fp->f_ops->fo_write(fp, &off, &uio, fp->f_cred, 0);
	fp->f_flag = (fp->f_flag & ~O_NONBLOCK) | (fflag & O_NONBLOCK);
	request_end(l);
	if (error != 0 && uio.uio_resid != size &&
	    (error == ERESTART || error == EINTR || error == EWOULDBLOCK))
		error = 0;
	if (error == ERESTART)
		error = EINTR;
	return error != 0 ? error : (ssize_t)(size - uio.uio_resid);
}

static ssize_t
nb_read(devminor_t minor, u64_t position, endpoint_t endpt,
    cp_grant_id_t grant, size_t size, int flags, cdev_id_t id)
{
	return nb_rw(minor, position, endpt, grant, size, flags, id,
	    UIO_READ);
}

static ssize_t
nb_write(devminor_t minor, u64_t position, endpoint_t endpt,
    cp_grant_id_t grant, size_t size, int flags, cdev_id_t id)
{
	return nb_rw(minor, position, endpt, grant, size, flags, id,
	    UIO_WRITE);
}

/*
 * An ioctl request: the request code gives the size and the direction of
 * its data, as in NetBSD (sys_ioctl).
 */
static int
nb_ioctl(devminor_t minor, unsigned long request, endpoint_t endpt,
    cp_grant_id_t grant, int flags, endpoint_t user_endpt, cdev_id_t id)
{
	lwp_t *l = request_begin(user_endpt, minor, id);
	struct file *fp;
	size_t size = IOCPARM_LEN(request);
	void *data = NULL;
	int error;

	(void)flags;
	if ((fp = file_get(minor)) == NULL) {
		request_end(l);
		return ENXIO;
	}
	if (size > 0)
		data = kmem_zalloc(size, KM_SLEEP);
	error = 0;
	if ((request & IOC_IN) && size > 0)
		error = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)data, size);
	if (error == 0)
		error = fp->f_ops->fo_ioctl(fp, request, data);
	if (error == EPASSTHROUGH)
		error = ENOTTY;
	if (error == 0 && (request & IOC_OUT) && size > 0)
		error = sys_safecopyto(endpt, grant, 0, (vir_bytes)data, size);
	if (data != NULL)
		kmem_free(data, size);
	request_end(l);
	return error;
}

static int
nb_cancel(devminor_t minor, endpoint_t endpt, cdev_id_t id)
{
	lwp_t *l;

	(void)minor;
	if ((l = nbkpi_request_lwp(endpt, id)) != NULL) {
		l->l_cancelled = true;
		if (l->l_waitcv != NULL)
			cv_broadcast(l->l_waitcv);
	}
	/* The thread of the request replies to it. */
	return EDONTREPLY;
}

static int
nb_select(devminor_t minor, unsigned int ops, endpoint_t endpt)
{
	lwp_t *l = request_begin(endpt, minor, 0);
	struct file *fp;
	unsigned int ready;

	if ((fp = file_get(minor)) == NULL) {
		request_end(l);
		return ENXIO;
	}
	l->l_selops = ops;
	ready = select_poll(fp, ops & ~CDEV_NOTIFY);
	request_end(l);
	return ready;
}

static const struct chardriver nb_tab = {
	.cdr_open	= nb_open,
	.cdr_close	= nb_close,
	.cdr_read	= nb_read,
	.cdr_write	= nb_write,
	.cdr_ioctl	= nb_ioctl,
	.cdr_cancel	= nb_cancel,
	.cdr_select	= nb_select,
};

void
nbkpi_task(const struct cdevsw *cdev)
{
	cdevsw = cdev;
	nbkpi_main(&nb_tab);
}
