/*
 * The host part of the character devices of libfbsdkpi: the character
 * driver of the process for VFS (libchardriver). See cdev.c for the
 * FreeBSD part.
 *
 * The thread that calls fbsdkpi_cdev_task() (the leader) receives the
 * requests of VFS. A request can wait for a long time (a read that waits
 * for data), thus the leader gives each open, close, read, write and ioctl
 * to a worker thread of the FreeBSD part and does not reply. VFS accepts
 * replies only from the endpoint of the driver, thus the leader sends all
 * replies: a worker puts its result on the done queue and notifies the
 * leader. A select runs on the leader: it does not wait. An mmap goes to a
 * worker also: the driver can make pages, and the pages of a device pager
 * can wait.
 *
 * Each open of a device makes a clone device (CDEV_CLONED) with a minor of
 * its own, thus the minor of a request after the open tells the open file.
 */
#include <minix/drivers.h>
#include <minix/chardriver.h>
#include <minix/vm.h>
#include <sys/ioccom.h>
#include <sys/mman.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "fbsdkpi_host.h"
#include "include/fbsdkpi.h"

/* The requests that a worker has, or that wait for a worker. The leader
 * uses this list only.
 */
static struct fbsdkpi_cdev_req *busy;

/* The results that the leader must send, and the minors with a select
 * event. The workers and the leader use them with 'qlock'.
 */
static pthread_mutex_t qlock = PTHREAD_MUTEX_INITIALIZER;
static struct fbsdkpi_cdev_req *done_head, **done_tail = &done_head;
static int *selwakes;
static size_t nselwakes, maxselwakes;

static endpoint_t leader_ep = NONE;
static pthread_t leader;

/* The selects that wait: a minor, the caller and the operations. */
struct cdev_sel {
	int		minor;
	endpoint_t	endpt;
	unsigned int	ops;
};
static struct cdev_sel *sels;
static size_t nsels, maxsels;

/* A FreeBSD error number (a positive value) as an error of MINIX-CS. The
 * numbers agree up to EOVERFLOW (84).
 */
static int
cdev_error(long e)
{

	return (e > 0 && e <= 84) ? -(int)e : EIO;
}

static void
wake_leader(void)
{

	if (!pthread_equal(pthread_self(), leader))
		(void)ipc_notify(leader_ep);
}

static void
host_cdev_done(struct fbsdkpi_cdev_req *req)
{

	pthread_mutex_lock(&qlock);
	req->next = NULL;
	*done_tail = req;
	done_tail = &req->next;
	pthread_mutex_unlock(&qlock);
	wake_leader();
}

static void
host_cdev_selwake(int minor)
{
	int *n;

	pthread_mutex_lock(&qlock);
	if (nselwakes == maxselwakes) {
		n = realloc(selwakes, (maxselwakes * 2 + 8) * sizeof(*n));
		if (n == NULL) {
			/* The minor of the last event stays: the leader
			 * examines all selects at an event of a minor that
			 * has no select.
			 */
			pthread_mutex_unlock(&qlock);
			wake_leader();
			return;
		}
		selwakes = n;
		maxselwakes = maxselwakes * 2 + 8;
	}
	selwakes[nselwakes++] = minor;
	pthread_mutex_unlock(&qlock);
	wake_leader();
}

static int
host_copy_grant(int endpt, int grant, unsigned long off, void *buf,
    unsigned long len, int to)
{
	int r;

	if (len == 0)
		return 0;
	if (to)
		r = sys_safecopyto(endpt, grant, off, (vir_bytes)buf, len);
	else
		r = sys_safecopyfrom(endpt, grant, off, (vir_bytes)buf, len);
	return r == OK ? 0 : EFAULT;
}

static int
host_copy_user(int user, unsigned long addr, void *buf,
    unsigned long len, int to)
{
	int r;

	if (len == 0)
		return 0;
	if (to)
		r = sys_datacopy(SELF, (vir_bytes)buf, user, addr, len);
	else
		r = sys_datacopy(user, addr, SELF, (vir_bytes)buf, len);
	return r == OK ? 0 : EFAULT;
}

/* Give a request to a worker. The reply goes later. */
static int
cdev_queue(int type, devminor_t minor, int flags, endpoint_t endpt,
    endpoint_t user, cdev_id_t id, cp_grant_id_t grant, size_t size,
    u64_t pos, unsigned long cmd)
{
	struct fbsdkpi_cdev_req *req;

	if ((req = calloc(1, sizeof(*req))) == NULL)
		return ENOMEM;
	req->type = type;
	req->minor = minor;
	req->flags = flags;
	req->endpt = endpt;
	req->user = user;
	req->id = id;
	req->grant = grant;
	req->size = size;
	req->pos = pos;
	req->cmd = cmd;
	req->next = busy;
	busy = req;
	fbsdkpi_cdev_start(req);
	return EDONTREPLY;
}

static void
cdev_unbusy(struct fbsdkpi_cdev_req *req)
{
	struct fbsdkpi_cdev_req **pp;

	for (pp = &busy; *pp != NULL; pp = &(*pp)->next)
		if (*pp == req) {
			*pp = req->next;
			return;
		}
}

static int
cdev_open(devminor_t minor, int access, endpoint_t user)
{
	int flags = 0;

	if (access & CDEV_R_BIT)
		flags |= FBSDKPI_CDEV_FREAD;
	if (access & CDEV_W_BIT)
		flags |= FBSDKPI_CDEV_FWRITE;
	return cdev_queue(FBSDKPI_CDEV_OPEN, minor, flags, VFS_PROC_NR, user,
	    chardriver_get_id(), GRANT_INVALID, 0, 0, 0);
}

static int
cdev_mmap(devminor_t minor, u64_t offset, size_t len, int access,
    endpoint_t user, int *memobj, u64_t *memobj_offset)
{
	int flags = 0;

	if (access & CDEV_R_BIT)
		flags |= FBSDKPI_CDEV_FREAD;
	if (access & CDEV_W_BIT)
		flags |= FBSDKPI_CDEV_FWRITE;
	return cdev_queue(FBSDKPI_CDEV_MMAP, minor, flags, VFS_PROC_NR, user,
	    chardriver_get_id(), GRANT_INVALID, len, offset, 0);
}

static int
cdev_close(devminor_t minor)
{
	size_t i;

	/* The selects of the file end. */
	for (i = 0; i < nsels; i++)
		if (sels[i].minor == minor)
			sels[i--] = sels[--nsels];
	return cdev_queue(FBSDKPI_CDEV_CLOSE, minor, 0, VFS_PROC_NR, NONE,
	    chardriver_get_id(), GRANT_INVALID, 0, 0, 0);
}

static ssize_t
cdev_read(devminor_t minor, u64_t pos, endpoint_t endpt, cp_grant_id_t grant,
    size_t size, int flags, cdev_id_t id)
{

	return cdev_queue(FBSDKPI_CDEV_READ, minor,
	    (flags & CDEV_NONBLOCK) ? FBSDKPI_CDEV_NONBLOCK : 0, endpt,
	    chardriver_get_user(), id, grant, size, pos, 0);
}

static ssize_t
cdev_write(devminor_t minor, u64_t pos, endpoint_t endpt, cp_grant_id_t grant,
    size_t size, int flags, cdev_id_t id)
{

	return cdev_queue(FBSDKPI_CDEV_WRITE, minor,
	    (flags & CDEV_NONBLOCK) ? FBSDKPI_CDEV_NONBLOCK : 0, endpt,
	    chardriver_get_user(), id, grant, size, pos, 0);
}

static int
cdev_ioctl(devminor_t minor, unsigned long request, endpoint_t endpt,
    cp_grant_id_t grant, int flags, endpoint_t user, cdev_id_t id)
{
	size_t size;
	int f = 0;

	if (_MINIX_IOCTL_BIG(request))
		size = _MINIX_IOCTL_SIZE_BIG(request);
	else
		size = _MINIX_IOCTL_SIZE(request);
	if (_MINIX_IOCTL_IOW(request))
		f |= FBSDKPI_CDEV_IN;
	if (_MINIX_IOCTL_IOR(request))
		f |= FBSDKPI_CDEV_OUT;
	if (flags & CDEV_NONBLOCK)
		f |= FBSDKPI_CDEV_NONBLOCK;
	return cdev_queue(FBSDKPI_CDEV_IOCTL, minor, f, endpt, user, id, grant,
	    size, 0, request);
}

static int
cdev_cancel(devminor_t minor, endpoint_t endpt, cdev_id_t id)
{
	struct fbsdkpi_cdev_req *req;

	for (req = busy; req != NULL; req = req->next)
		if (req->minor == minor && req->endpt == endpt &&
		    req->id == id)
			break;
	/* No request: the reply is on the done queue, or was sent. */
	if (req == NULL || !fbsdkpi_cdev_cancel(req))
		return EDONTREPLY;
	cdev_unbusy(req);
	free(req);
	return EINTR;
}

static int
cdev_select(devminor_t minor, unsigned int ops, endpoint_t endpt)
{
	struct cdev_sel *n;
	unsigned int want;
	int ready;
	size_t i;

	want = ops & (CDEV_OP_RD | CDEV_OP_WR | CDEV_OP_ERR);
	ready = fbsdkpi_cdev_poll(minor, want, (ops & CDEV_NOTIFY) != 0);
	if (ready < 0)
		return cdev_error(-ready);
	if (ready != 0 || !(ops & CDEV_NOTIFY))
		return ready;

	for (i = 0; i < nsels; i++)
		if (sels[i].minor == minor && sels[i].endpt == endpt) {
			sels[i].ops |= want;
			return 0;
		}
	if (nsels == maxsels) {
		n = realloc(sels, (maxsels * 2 + 8) * sizeof(*n));
		if (n == NULL)
			return ENOMEM;
		sels = n;
		maxsels = maxsels * 2 + 8;
	}
	sels[nsels].minor = minor;
	sels[nsels].endpt = endpt;
	sels[nsels].ops = want;
	nsels++;
	return 0;
}

static void
cdev_reply(struct fbsdkpi_cdev_req *req)
{
	int r;

	/* A request of VM: the worker has told VM. */
	if (req->type == FBSDKPI_CDEV_VMFAULT ||
	    req->type == FBSDKPI_CDEV_VMUNMAP)
		return;
	if (req->result < 0)
		r = cdev_error(-req->result);
	else if (req->type == FBSDKPI_CDEV_OPEN)
		r = CDEV_CLONED | (int)req->result;
	else
		r = (int)req->result;

	if (req->type == FBSDKPI_CDEV_OPEN)
		chardriver_reply_open(req->endpt, req->id, r);
	else if (req->type == FBSDKPI_CDEV_MMAP)
		chardriver_reply_mmap(req->endpt, req->id, r, req->memobj,
		    req->memobj_offset);
	else
		chardriver_reply_task(req->endpt, req->id, r);
}

/* Examine the select of a minor again; minor -1: all selects. */
static void
cdev_reselect(int minor)
{
	int ready;
	size_t i;

	for (i = 0; i < nsels; i++) {
		if (minor != -1 && sels[i].minor != minor)
			continue;
		ready = fbsdkpi_cdev_poll(sels[i].minor, sels[i].ops, 1);
		if (ready == 0)
			continue;
		chardriver_reply_select(sels[i].endpt, sels[i].minor,
		    ready < 0 ? cdev_error(-ready) : ready);
		sels[i--] = sels[--nsels];
	}
}

/* Send the results of the workers, and examine the selects with events. */
static void
cdev_drain(void)
{
	struct fbsdkpi_cdev_req *req;
	int *wakes;
	size_t i, n;

	pthread_mutex_lock(&qlock);
	req = done_head;
	done_head = NULL;
	done_tail = &done_head;
	wakes = selwakes;
	n = nselwakes;
	selwakes = NULL;
	nselwakes = maxselwakes = 0;
	pthread_mutex_unlock(&qlock);

	while (req != NULL) {
		struct fbsdkpi_cdev_req *next = req->next;

		cdev_unbusy(req);
		cdev_reply(req);
		free(req);
		req = next;
	}
	for (i = 0; i < n; i++)
		cdev_reselect(wakes[i]);
	free(wakes);
}

static void
cdev_other(message *m, int ipc_status)
{

	/* A request of VM to the pager of a memory object: a worker runs
	 * it. Else a notification from a worker: cdev_drain() runs after
	 * each message.
	 */
	if (m->m_source != VM_PROC_NR)
		return;
	if (m->m_type == VM_MEMOBJ_FAULT)
		(void)cdev_queue(FBSDKPI_CDEV_VMFAULT, m->m_lsys_vm_memobj.id,
		    (m->m_lsys_vm_memobj.flags & VM_MEMOBJ_FAULT_WRITE) ?
		    FBSDKPI_CDEV_FWRITE : 0, VM_PROC_NR, NONE, 0,
		    GRANT_INVALID, 0, m->m_lsys_vm_memobj.offset, 0);
	else if (m->m_type == VM_MEMOBJ_UNMAPPED)
		(void)cdev_queue(FBSDKPI_CDEV_VMUNMAP, m->m_lsys_vm_memobj.id,
		    0, VM_PROC_NR, NONE, 0, GRANT_INVALID, 0, 0, 0);
}

static int
host_mmap_give(int memobj, int user)
{
	int r;

	return (r = vm_memobj_give(memobj, user)) < 0 ? -r : r;
}

static int
host_user_map(int memobj, int user, unsigned long long off,
    unsigned long len, int prot, unsigned long *addr)
{
	void *va;
	int r;

	if ((r = vm_memobj_map(memobj, user, NULL, len, off, prot,
	    MAP_SHARED, &va)) != OK)
		return r < 0 ? -r : r;
	*addr = (unsigned long)va;
	return 0;
}

static int
host_newfd(int user, int minor, int cloexec)
{

	/* The driver loop accepts the requests of the new file. */
	chardriver_open_minor(minor);
	/* The errors of a system process are negative. */
	return copyfd(user, minor,
	    COPYFD_NEWCDEV | (cloexec ? COPYFD_CLOEXEC : 0));
}

static int
host_fdminor(int user, int fd)
{

	return copyfd(user, fd, COPYFD_CDEVMINOR);
}

static int
host_closefd(int user, int fd)
{

	return copyfd(user, fd, COPYFD_CLOSE);
}

static const struct fbsdkpi_cdev_host cdev_host = {
	.done		= host_cdev_done,
	.selwake	= host_cdev_selwake,
	.copy_grant	= host_copy_grant,
	.copy_user	= host_copy_user,
	.mmap_give	= host_mmap_give,
	.user_map	= host_user_map,
	.newfd		= host_newfd,
	.fdminor	= host_fdminor,
	.closefd	= host_closefd,
};

static const struct chardriver cdev_driver = {
	.cdr_open	= cdev_open,
	.cdr_close	= cdev_close,
	.cdr_read	= cdev_read,
	.cdr_write	= cdev_write,
	.cdr_ioctl	= cdev_ioctl,
	.cdr_mmap	= cdev_mmap,
	.cdr_cancel	= cdev_cancel,
	.cdr_select	= cdev_select,
	.cdr_other	= cdev_other,
};

void
fbsdkpi_cdev_task(void)
{
	message m;
	int r, status;

	leader = pthread_self();
	leader_ep = sef_self();
	fbsdkpi_service_pages_init();
	fbsdkpi_cdev_init(&cdev_host);
	chardriver_announce();
	for (;;) {
		cdev_drain();
		if ((r = sef_receive_status(ANY, &m, &status)) != OK) {
			if (r == EINTR)
				continue;
			panic("fbsdkpi_cdev_task: sef_receive_status: %d", r);
		}
		chardriver_process(&cdev_driver, &m, status);
	}
}
