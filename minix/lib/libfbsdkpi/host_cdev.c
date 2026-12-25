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
 *
 * If the kernel has the receive pool of a service (docs/service-threads.md),
 * pool workers also receive the requests of VFS. A pool worker runs a read,
 * write or ioctl itself and replies as the leader: no other thread must
 * wake up. It gives all other messages to the leader (the mailbox). If VFS
 * does not wait for the reply, the reply goes on the done queue, and the
 * leader sends it.
 *
 * The leader gives the list of the devices (make_dev(9)) and aliases to
 * devfs: it publishes the list as the DS memory key "devfs.LABEL" each
 * time the list changes (docs/devfs.md).
 */
#include <minix/drivers.h>
#include <minix/ds.h>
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

/* The requests that a worker has, or that wait for a worker. */
static pthread_mutex_t busy_lock = PTHREAD_MUTEX_INITIALIZER;
static struct fbsdkpi_cdev_req *busy;

/* The most workers of the receive pool. */
#define CDEV_POOL_WORKERS	4

/* Set in a worker of the receive pool. */
static __thread int in_pool;

/* The messages that pool workers give to the leader, with 'qlock'. */
struct cdev_fwd {
	struct cdev_fwd	*next;
	message		 m;
	int		 status;
};
static struct cdev_fwd *fwd_head, **fwd_tail = &fwd_head;

/* The results that the leader must send, and the minors with a select
 * event. The workers and the leader use them with 'qlock'.
 */
static pthread_mutex_t qlock = PTHREAD_MUTEX_INITIALIZER;
static struct fbsdkpi_cdev_req *done_head, **done_tail = &done_head;
static int *selwakes;
static size_t nselwakes, maxselwakes;

static endpoint_t leader_ep = NONE;
static pthread_t leader;

/* The generation of the device list in DS, and a change since then. */
static unsigned int nodes_gen;
static int nodes_published;
static volatile int nodes_dirty = 1;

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

static void cdev_unbusy(struct fbsdkpi_cdev_req *req);
static int cdev_status(const struct fbsdkpi_cdev_req *req);

/*
 * A pool worker replies to a read, write or ioctl as the leader. Give 0 if
 * VFS does not wait for the reply now.
 */
static int
pool_reply(struct fbsdkpi_cdev_req *req)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_type = CDEV_REPLY;
	m.m_lchardriver_vfs_reply.status = cdev_status(req);
	m.m_lchardriver_vfs_reply.id = req->id;
	return _ipc_pool_sendnb(req->endpt, &m) == OK;
}

static void
host_cdev_done(struct fbsdkpi_cdev_req *req)
{

	if (in_pool && pool_reply(req)) {
		cdev_unbusy(req);
		free(req);
		return;
	}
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

/*
 * The errors of FreeBSD are positive, and those of MINIX services negative:
 * -EFAULT is here the EFAULT of the FreeBSD part.
 */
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
	return r == OK ? 0 : -EFAULT;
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
	return r == OK ? 0 : -EFAULT;
}

/* Make a request and put it on the busy list. */
static struct fbsdkpi_cdev_req *
cdev_req(int type, devminor_t minor, int flags, endpoint_t endpt,
    endpoint_t user, cdev_id_t id, cp_grant_id_t grant, size_t size,
    u64_t pos, unsigned long cmd)
{
	struct fbsdkpi_cdev_req *req;

	if ((req = calloc(1, sizeof(*req))) == NULL)
		return NULL;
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
	pthread_mutex_lock(&busy_lock);
	req->next = busy;
	busy = req;
	pthread_mutex_unlock(&busy_lock);
	return req;
}

/* Give a request to a worker. The reply goes later. */
static int
cdev_queue(int type, devminor_t minor, int flags, endpoint_t endpt,
    endpoint_t user, cdev_id_t id, cp_grant_id_t grant, size_t size,
    u64_t pos, unsigned long cmd)
{
	struct fbsdkpi_cdev_req *req;

	if ((req = cdev_req(type, minor, flags, endpt, user, id, grant, size,
	    pos, cmd)) == NULL)
		return ENOMEM;
	fbsdkpi_cdev_start(req);
	return EDONTREPLY;
}

static void
cdev_unbusy(struct fbsdkpi_cdev_req *req)
{
	struct fbsdkpi_cdev_req **pp;

	pthread_mutex_lock(&busy_lock);
	for (pp = &busy; *pp != NULL; pp = &(*pp)->next)
		if (*pp == req) {
			*pp = req->next;
			break;
		}
	pthread_mutex_unlock(&busy_lock);
}

/* The flags and the data size of an ioctl. */
static int
cdev_ioctl_flags(unsigned long request, int flags, size_t *sizep)
{
	int f = 0;

	if (_MINIX_IOCTL_BIG(request))
		*sizep = _MINIX_IOCTL_SIZE_BIG(request);
	else
		*sizep = _MINIX_IOCTL_SIZE(request);
	if (_MINIX_IOCTL_IOW(request))
		f |= FBSDKPI_CDEV_IN;
	if (_MINIX_IOCTL_IOR(request))
		f |= FBSDKPI_CDEV_OUT;
	if (flags & CDEV_NONBLOCK)
		f |= FBSDKPI_CDEV_NONBLOCK;
	return f;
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
	int f;

	f = cdev_ioctl_flags(request, flags, &size);
	return cdev_queue(FBSDKPI_CDEV_IOCTL, minor, f, endpt, user, id, grant,
	    size, 0, request);
}

static int
cdev_cancel(devminor_t minor, endpoint_t endpt, cdev_id_t id)
{
	struct fbsdkpi_cdev_req *req;
	int cancelled = 0;

	/* The lock keeps the request: a pool worker frees it only after
	 * cdev_unbusy().
	 */
	pthread_mutex_lock(&busy_lock);
	for (req = busy; req != NULL; req = req->next)
		if (req->minor == minor && req->endpt == endpt &&
		    req->id == id)
			break;
	if (req != NULL)
		cancelled = fbsdkpi_cdev_cancel(req);
	pthread_mutex_unlock(&busy_lock);
	/* No request: the reply is on the done queue, or was sent. */
	if (!cancelled)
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

/* The status of the reply to VFS. */
static int
cdev_status(const struct fbsdkpi_cdev_req *req)
{

	if (req->result < 0)
		return cdev_error(-req->result);
	if (req->type == FBSDKPI_CDEV_OPEN)
		return CDEV_CLONED | (int)req->result;
	return (int)req->result;
}

static void
cdev_reply(struct fbsdkpi_cdev_req *req)
{
	int r;

	/* A request of VM: the worker has told VM. TTY wants no reply. */
	if (req->type == FBSDKPI_CDEV_VMFAULT ||
	    req->type == FBSDKPI_CDEV_VMUNMAP ||
	    req->type == FBSDKPI_CDEV_TTYDRAW)
		return;
	r = cdev_status(req);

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

	/* A notification of TTY: it drew on the frame buffer of the
	 * consoles (fbsdkpi_tty_drawn in fbsdkpi.h). A worker runs the
	 * function of the driver.
	 */
	if (m->m_source == TTY_PROC_NR && is_ipc_notify(ipc_status)) {
		(void)cdev_queue(FBSDKPI_CDEV_TTYDRAW, 0, 0, TTY_PROC_NR, NONE,
		    0, GRANT_INVALID, 0, 0, 0);
		return;
	}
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
host_newfd(int user, int minor, int cloexec, off_t size)
{

	/* The driver loop accepts the requests of the new file. */
	chardriver_open_minor(minor);
	/* The errors of a system process are negative. */
	return copyfd_newcdev(user, minor, cloexec ? COPYFD_CLOEXEC : 0,
	    size);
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

/* Give a message to the leader. */
static void
pool_forward(const message *m, int status)
{
	struct cdev_fwd *f;

	if ((f = malloc(sizeof(*f))) == NULL)
		panic("fbsdkpi: no memory for a message to the leader");
	f->m = *m;
	f->status = status;
	f->next = NULL;
	pthread_mutex_lock(&qlock);
	*fwd_tail = f;
	fwd_tail = &f->next;
	pthread_mutex_unlock(&qlock);
	(void)ipc_notify(leader_ep);
}

static struct fbsdkpi_cdev_req *
host_pool_next(void)
{
	struct fbsdkpi_cdev_req *req;
	message m;
	size_t size;
	int r, status, type, f;

	in_pool = 1;
	for (;;) {
		if ((r = _ipc_pool_receive(ANY, &m, &status)) != OK) {
			if (r == EINTR)
				continue;
			panic("fbsdkpi: POOLRECV: %d", r);
		}
		if (is_ipc_notify(status) || m.m_source != VFS_PROC_NR ||
		    (m.m_type != CDEV_READ && m.m_type != CDEV_WRITE &&
		    m.m_type != CDEV_IOCTL)) {
			pool_forward(&m, status);
			continue;
		}
		if (m.m_type == CDEV_IOCTL) {
			type = FBSDKPI_CDEV_IOCTL;
			f = cdev_ioctl_flags(m.m_vfs_lchardriver_readwrite.request,
			    m.m_vfs_lchardriver_readwrite.flags, &size);
		} else {
			type = m.m_type == CDEV_READ ? FBSDKPI_CDEV_READ :
			    FBSDKPI_CDEV_WRITE;
			f = (m.m_vfs_lchardriver_readwrite.flags &
			    CDEV_NONBLOCK) ? FBSDKPI_CDEV_NONBLOCK : 0;
			size = m.m_vfs_lchardriver_readwrite.count;
		}
		req = cdev_req(type, m.m_vfs_lchardriver_readwrite.minor, f,
		    m.m_source, m.m_vfs_lchardriver_readwrite.user,
		    m.m_vfs_lchardriver_readwrite.id,
		    m.m_vfs_lchardriver_readwrite.grant, size,
		    type == FBSDKPI_CDEV_IOCTL ? 0 :
		    m.m_vfs_lchardriver_readwrite.pos,
		    type == FBSDKPI_CDEV_IOCTL ?
		    m.m_vfs_lchardriver_readwrite.request : 0);
		if (req == NULL) {
			pool_forward(&m, status);
			continue;
		}
		return req;
	}
}

static void
host_nodes_changed(void)
{

	nodes_dirty = 1;
	wake_leader();
}

/*
 * Publish the list of the devices and aliases for devfs, if it changed.
 */
static void
publish_nodes(void)
{
	char key[DS_MAX_KEYLEN], label[DS_MAX_KEYLEN];
	unsigned int gen;
	char *buf;
	int len, r;

	if (!nodes_dirty)
		return;
	nodes_dirty = 0;
	len = fbsdkpi_cdev_nodes(NULL, 0, &gen);
	if (nodes_published && gen == nodes_gen)
		return;
	if ((r = ds_retrieve_label_name(label, sef_self())) != OK) {
		printf("fbsdkpi: no label for the device list: %d\n", r);
		return;
	}
	snprintf(key, sizeof(key), "devfs.%s", label);
	for (;;) {
		if ((buf = malloc(len + 1)) == NULL) {
			nodes_dirty = 1;
			return;
		}
		r = fbsdkpi_cdev_nodes(buf, len + 1, &gen);
		if (r <= len)
			break;
		free(buf);
		len = r;
	}
	if ((r = ds_publish_mem(key, buf, r + 1, DSF_OVERWRITE)) != OK)
		printf("fbsdkpi: cannot publish %s: %d\n", key, r);
	else {
		nodes_gen = gen;
		nodes_published = 1;
	}
	free(buf);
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
	.pool_next	= host_pool_next,
	.nodes_changed	= host_nodes_changed,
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

/* Handle the messages that pool workers gave to the leader. */
static void
cdev_forwarded(void)
{
	struct cdev_fwd *f, *next;

	pthread_mutex_lock(&qlock);
	f = fwd_head;
	fwd_head = NULL;
	fwd_tail = &fwd_head;
	pthread_mutex_unlock(&qlock);
	for (; f != NULL; f = next) {
		next = f->next;
		chardriver_process(&cdev_driver, &f->m, f->status);
		free(f);
	}
}

void
fbsdkpi_cdev_service(void)
{

	leader = pthread_self();
	leader_ep = sef_self();
	fbsdkpi_service_pages_init();
	fbsdkpi_cdev_init(&cdev_host);
	chardriver_announce();
}

void
fbsdkpi_cdev_message(const void *msg, int status)
{
	message m = *(const message *)msg;

	chardriver_process(&cdev_driver, &m, status);
}

void
fbsdkpi_cdev_work(void)
{

	cdev_drain();
	cdev_forwarded();
	publish_nodes();
}

void
fbsdkpi_cdev_task(void)
{
	message m;
	int r, status;

	fbsdkpi_cdev_service();
	if (_minix_ipcvecs.pool_receive != NULL)
		(void)fbsdkpi_cdev_pool_start(CDEV_POOL_WORKERS);
	for (;;) {
		fbsdkpi_cdev_work();
		if ((r = sef_receive_status(ANY, &m, &status)) != OK) {
			if (r == EINTR)
				continue;
			panic("fbsdkpi_cdev_task: sef_receive_status: %d", r);
		}
		fbsdkpi_cdev_message(&m, status);
	}
}
