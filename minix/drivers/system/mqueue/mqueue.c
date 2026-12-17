/*
 * The POSIX message queue driver: /dev/mqueue. See <sys/ioc_mqueue.h> for
 * the interface.
 *
 * Minor 0 is the cloning device. Each open of it gives a new minor: a
 * descriptor. MQIOC_OPEN binds a descriptor to a queue, which it makes or
 * finds by name. VFS keeps the open file: fork(2) shares the descriptor and
 * close-on-exec closes it, as POSIX requires for message queue descriptors.
 *
 * A queue keeps its messages in order of priority, and in order of arrival
 * for the same priority. A read or write that cannot continue waits in the
 * list of its queue, until a change of the queue, its time-out, or a signal
 * (cancel).
 */

#include <minix/drivers.h>
#include <minix/chardriver.h>
#include <minix/timers.h>
#include <sys/ioc_mqueue.h>
#include <sys/queue.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <string.h>
#include <time.h>
#include <assert.h>

#define CLONE_MINOR	0		/* the minor of /dev/mqueue */
#define NR_DESC		256		/* most descriptors, minor 1 and up */
#define NR_QUEUES	64		/* most queues */
#define NR_WAITS	128		/* most reads and writes that wait */

struct mq_msg {
	TAILQ_ENTRY(mq_msg) m_next;
	unsigned int m_prio;
	size_t m_len;
	char m_text[];
};

struct mq_wait {
	int w_in_use;
	int w_write;			/* a write, not a read */
	int w_desc;			/* the descriptor (minor) */
	int w_queue;			/* the queue (index) */
	endpoint_t w_endpt;		/* VFS, for the reply */
	cdev_id_t w_id;
	cp_grant_id_t w_grant;
	size_t w_size;
	minix_timer_t w_timer;
	TAILQ_ENTRY(mq_wait) w_next;
};

struct mq_queue {
	int q_in_use;
	char q_name[NAME_MAX + 1];	/* empty: unlinked */
	uid_t q_uid;
	gid_t q_gid;
	mode_t q_mode;
	long q_maxmsg;
	long q_msgsize;
	long q_curmsgs;
	unsigned int q_refs;		/* bound descriptors */
	TAILQ_HEAD(, mq_msg) q_msgs;
	TAILQ_HEAD(, mq_wait) q_waits;
	/* mq_notify(3) */
	int q_notify_desc;		/* -1: none */
	endpoint_t q_notify_endpt;
	int q_notify_signo;
};

struct mq_desc {
	int d_in_use;
	int d_queue;			/* -1: not bound */
	int d_access;			/* O_RDONLY, O_WRONLY or O_RDWR */
	endpoint_t d_sel_endpt;		/* select(2): VFS */
	unsigned int d_sel_ops;		/* select(2): operations to tell */
};

/* A time-out for the next read or write of a thread (an endpoint slot). */
struct mq_deadline {
	int dl_valid;
	int dl_bad;			/* not a valid time: EINVAL on a wait */
	int dl_desc;
	clock_t dl_ticks;		/* uptime at the time-out */
};

static struct mq_desc desc[NR_DESC + 1];
static struct mq_queue queues[NR_QUEUES];
static struct mq_wait waits[NR_WAITS];
static struct mq_deadline deadlines[NR_PROCS];

static int mq_open(devminor_t minor, int access, endpoint_t user_endpt);
static int mq_close(devminor_t minor);
static ssize_t mq_read(devminor_t minor, u64_t position, endpoint_t endpt,
	cp_grant_id_t grant, size_t size, int flags, cdev_id_t id);
static ssize_t mq_write(devminor_t minor, u64_t position, endpoint_t endpt,
	cp_grant_id_t grant, size_t size, int flags, cdev_id_t id);
static int mq_ioctl(devminor_t minor, unsigned long request,
	endpoint_t endpt, cp_grant_id_t grant, int flags,
	endpoint_t user_endpt, cdev_id_t id);
static int mq_cancel(devminor_t minor, endpoint_t endpt, cdev_id_t id);
static int mq_select(devminor_t minor, unsigned int ops, endpoint_t endpt);
static void mq_alarm(clock_t stamp);

static struct chardriver mq_dtab = {
	.cdr_open	= mq_open,
	.cdr_close	= mq_close,
	.cdr_read	= mq_read,
	.cdr_write	= mq_write,
	.cdr_ioctl	= mq_ioctl,
	.cdr_cancel	= mq_cancel,
	.cdr_select	= mq_select,
	.cdr_alarm	= mq_alarm,
};

static struct mq_desc *
desc_get(devminor_t minor)
{

	if (minor < 1 || minor > NR_DESC || !desc[minor].d_in_use)
		return NULL;
	return &desc[minor];
}

static struct mq_queue *
desc_queue(devminor_t minor)
{
	struct mq_desc *d;

	if ((d = desc_get(minor)) == NULL || d->d_queue < 0)
		return NULL;
	return &queues[d->d_queue];
}

static void
queue_free_if_unused(struct mq_queue *q)
{
	struct mq_msg *msg;

	if (q->q_refs > 0 || q->q_name[0] != '\0')
		return;
	assert(TAILQ_EMPTY(&q->q_waits));
	while ((msg = TAILQ_FIRST(&q->q_msgs)) != NULL) {
		TAILQ_REMOVE(&q->q_msgs, msg, m_next);
		free(msg);
	}
	q->q_in_use = 0;
}

/*
 * Check that the user of 'endpt' may open queue 'q' with the access
 * 'access' (O_RDONLY, O_WRONLY or O_RDWR).
 */
static int
queue_access(const struct mq_queue *q, endpoint_t endpt, int access)
{
	mode_t want, have;
	uid_t uid;

	uid = getnuid(endpt);
	if (uid == 0)
		return OK;
	want = 0;
	if (access == O_RDONLY || access == O_RDWR)
		want |= S_IROTH;
	if (access == O_WRONLY || access == O_RDWR)
		want |= S_IWOTH;
	if (uid == q->q_uid)
		have = (q->q_mode >> 6) & 07;
	else if (getngid(endpt) == q->q_gid)
		have = (q->q_mode >> 3) & 07;
	else
		have = q->q_mode & 07;
	return (have & want) == want ? OK : EACCES;
}

static struct mq_queue *
queue_find(const char *name)
{
	int i;

	for (i = 0; i < NR_QUEUES; i++)
		if (queues[i].q_in_use &&
		    strcmp(queues[i].q_name, name) == 0)
			return &queues[i];
	return NULL;
}

static int
check_name(const char *name)
{

	/* POSIX: a name starts with a slash. It has no other slash here. */
	if (name[0] != '/' || name[1] == '\0' || strchr(name + 1, '/') != NULL)
		return EINVAL;
	return OK;
}

/*===========================================================================*
 *				Messages				     *
 *===========================================================================*/

/* Take the first message of the highest priority. */
static struct mq_msg *
queue_take(struct mq_queue *q)
{
	struct mq_msg *msg;

	if ((msg = TAILQ_FIRST(&q->q_msgs)) != NULL) {
		TAILQ_REMOVE(&q->q_msgs, msg, m_next);
		q->q_curmsgs--;
	}
	return msg;
}

/* Put 'msg' after the messages of the same or a higher priority. */
static void
queue_put(struct mq_queue *q, struct mq_msg *msg)
{
	struct mq_msg *m;

	TAILQ_FOREACH(m, &q->q_msgs, m_next)
		if (m->m_prio < msg->m_prio)
			break;
	if (m != NULL)
		TAILQ_INSERT_BEFORE(m, msg, m_next);
	else
		TAILQ_INSERT_TAIL(&q->q_msgs, msg, m_next);
	q->q_curmsgs++;
}

/*
 * Do a write: copy the header and the text of the message from the grant.
 * Return the number of bytes, EAGAIN if the queue is full, or an error.
 */
static ssize_t
do_send(struct mq_queue *q, endpoint_t endpt, cp_grant_id_t grant,
	size_t size)
{
	struct mq_send_hdr hdr;
	struct mq_msg *msg;
	size_t len;
	int r;

	if (size < sizeof(hdr))
		return EINVAL;
	len = size - sizeof(hdr);
	if ((long)len > q->q_msgsize)
		return EMSGSIZE;
	if ((r = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)&hdr,
	    sizeof(hdr))) != OK)
		return r;
	if (hdr.prio >= MQ_PRIO_MAX)
		return EINVAL;
	if (q->q_curmsgs >= q->q_maxmsg)
		return EAGAIN;
	if ((msg = malloc(sizeof(*msg) + len)) == NULL)
		return ENOMEM;
	if (len > 0 && (r = sys_safecopyfrom(endpt, grant, sizeof(hdr),
	    (vir_bytes)msg->m_text, len)) != OK) {
		free(msg);
		return r;
	}
	msg->m_prio = hdr.prio;
	msg->m_len = len;
	queue_put(q, msg);
	return size;
}

/*
 * Do a read: copy the header and the text of the first message to the
 * grant. Return the number of bytes, EAGAIN if the queue is empty, or an
 * error.
 */
static ssize_t
do_receive(struct mq_queue *q, endpoint_t endpt, cp_grant_id_t grant,
	size_t size)
{
	struct mq_recv_hdr hdr;
	struct mq_msg *msg;
	int r;

	if (size < sizeof(hdr) || (long)(size - sizeof(hdr)) < q->q_msgsize)
		return EMSGSIZE;
	if ((msg = TAILQ_FIRST(&q->q_msgs)) == NULL)
		return EAGAIN;
	hdr.prio = msg->m_prio;
	hdr.len = msg->m_len;
	if ((r = sys_safecopyto(endpt, grant, 0, (vir_bytes)&hdr,
	    sizeof(hdr))) != OK)
		return r;
	if (msg->m_len > 0 && (r = sys_safecopyto(endpt, grant, sizeof(hdr),
	    (vir_bytes)msg->m_text, msg->m_len)) != OK)
		return r;
	queue_take(q);
	r = sizeof(hdr) + msg->m_len;
	free(msg);
	return r;
}

/*===========================================================================*
 *				Waits					     *
 *===========================================================================*/

static void
wait_end(struct mq_queue *q, struct mq_wait *w, ssize_t r)
{

	TAILQ_REMOVE(&q->q_waits, w, w_next);
	if (tmr_is_set(&w->w_timer))
		cancel_timer(&w->w_timer);
	w->w_in_use = 0;
	if (r != EDONTREPLY)
		chardriver_reply_task(w->w_endpt, w->w_id, r);
}

static void
wait_timeout(int index)
{
	struct mq_wait *w = &waits[index];

	if (w->w_in_use)
		wait_end(&queues[w->w_queue], w, ETIMEDOUT);
}

/* Tell select(2) callers and mq_notify(3) about a change of the queue. */
static void
queue_changed(struct mq_queue *q, int was_empty)
{
	struct mq_desc *d;
	struct mq_wait *w;
	unsigned int ops;
	int i, readers;

	/* Tell VFS about each descriptor of the queue that it selects. VFS
	 * asks again for the next notification.
	 */
	for (i = 1; i <= NR_DESC; i++) {
		d = &desc[i];
		if (!d->d_in_use || d->d_queue < 0 ||
		    &queues[d->d_queue] != q ||
		    d->d_sel_ops == 0)
			continue;
		ops = 0;
		if ((d->d_sel_ops & CDEV_OP_RD) && q->q_curmsgs > 0)
			ops |= CDEV_OP_RD;
		if ((d->d_sel_ops & CDEV_OP_WR) && q->q_curmsgs < q->q_maxmsg)
			ops |= CDEV_OP_WR;
		if (ops != 0) {
			chardriver_reply_select(d->d_sel_endpt, i, ops);
			d->d_sel_ops &= ~ops;
		}
	}

	/* mq_notify(3): a message arrives in an empty queue, and no thread
	 * waits to receive it. The registration ends with the signal.
	 */
	if (was_empty && q->q_curmsgs > 0 && q->q_notify_desc >= 0) {
		readers = 0;
		TAILQ_FOREACH(w, &q->q_waits, w_next)
			if (!w->w_write)
				readers++;
		if (readers == 0) {
			if (q->q_notify_signo != 0)
				(void)sys_kill(q->q_notify_endpt,
				    q->q_notify_signo);
			q->q_notify_desc = -1;
		}
	}
}

/*
 * Give the waits of 'q' a new try, in the order of arrival, until no wait
 * can continue.
 */
static void
queue_retry(struct mq_queue *q)
{
	struct mq_wait *w, *next;
	ssize_t r;
	int again, was_empty;

	do {
		again = FALSE;
		for (w = TAILQ_FIRST(&q->q_waits); w != NULL; w = next) {
			next = TAILQ_NEXT(w, w_next);
			was_empty = q->q_curmsgs == 0;
			if (w->w_write)
				r = do_send(q, w->w_endpt, w->w_grant,
				    w->w_size);
			else
				r = do_receive(q, w->w_endpt, w->w_grant,
				    w->w_size);
			if (r == EAGAIN)
				continue;
			wait_end(q, w, r);
			if (r >= 0) {
				queue_changed(q, was_empty);
				again = TRUE;
			}
		}
	} while (again);
}

/*
 * The read or write of 'id' cannot continue now: let it wait, with the
 * time-out that its thread set with MQIOC_DEADLINE for this descriptor.
 */
static int
wait_start(struct mq_queue *q, devminor_t minor, int write,
	endpoint_t endpt, cdev_id_t id, cp_grant_id_t grant, size_t size)
{
	struct mq_deadline *dl;
	struct mq_wait *w;
	clock_t now;
	int i, slot;

	for (i = 0; i < NR_WAITS; i++)
		if (!waits[i].w_in_use)
			break;
	if (i == NR_WAITS)
		return EAGAIN;
	w = &waits[i];

	/* VFS gives the endpoint of the calling thread as the ID. */
	slot = _ENDPOINT_P(id);
	dl = (slot >= 0 && slot < NR_PROCS) ? &deadlines[slot] : NULL;
	if (dl != NULL && dl->dl_valid) {
		dl->dl_valid = FALSE;
		if (dl->dl_desc == minor) {
			if (dl->dl_bad)
				return EINVAL;
			now = getticks();
			/* The tick counter wraps: compare the difference. */
			if ((int32_t)(dl->dl_ticks - now) <= 0)
				return ETIMEDOUT;
			set_timer(&w->w_timer, dl->dl_ticks - now,
			    wait_timeout, i);
		}
	}

	w->w_in_use = 1;
	w->w_write = write;
	w->w_desc = minor;
	w->w_queue = q - queues;
	w->w_endpt = endpt;
	w->w_id = id;
	w->w_grant = grant;
	w->w_size = size;
	TAILQ_INSERT_TAIL(&q->q_waits, w, w_next);
	return EDONTREPLY;
}

/* A read or write that does not wait does not use the time-out. */
static void
deadline_clear(cdev_id_t id)
{
	int slot;

	slot = _ENDPOINT_P(id);
	if (slot >= 0 && slot < NR_PROCS)
		deadlines[slot].dl_valid = FALSE;
}

/*===========================================================================*
 *				Driver calls				     *
 *===========================================================================*/

static int
mq_open(devminor_t minor, int UNUSED(access), endpoint_t UNUSED(user_endpt))
{
	int i;

	if (minor != CLONE_MINOR)
		return ENXIO;
	for (i = 1; i <= NR_DESC; i++)
		if (!desc[i].d_in_use)
			break;
	if (i > NR_DESC)
		return ENFILE;
	desc[i].d_in_use = 1;
	desc[i].d_queue = -1;
	desc[i].d_access = O_RDWR;
	desc[i].d_sel_ops = 0;
	return CDEV_CLONED | i;
}

static int
mq_close(devminor_t minor)
{
	struct mq_desc *d;
	struct mq_queue *q;

	struct mq_wait *w, *next;

	if ((d = desc_get(minor)) == NULL)
		return OK;
	if (d->d_queue >= 0) {
		q = &queues[d->d_queue];
		for (w = TAILQ_FIRST(&q->q_waits); w != NULL; w = next) {
			next = TAILQ_NEXT(w, w_next);
			if (w->w_desc == minor)
				wait_end(q, w, EBADF);
		}
		/* POSIX: the close removes the notification of the
		 * descriptor.
		 */
		if (q->q_notify_desc == minor)
			q->q_notify_desc = -1;
		q->q_refs--;
		queue_free_if_unused(q);
	}
	d->d_in_use = 0;
	return OK;
}

static ssize_t
mq_read(devminor_t minor, u64_t UNUSED(position), endpoint_t endpt,
	cp_grant_id_t grant, size_t size, int flags, cdev_id_t id)
{
	struct mq_desc *d;
	struct mq_queue *q;
	ssize_t r;

	if ((q = desc_queue(minor)) == NULL)
		return EBADF;
	d = desc_get(minor);
	if (d->d_access == O_WRONLY)
		return EBADF;
	r = do_receive(q, endpt, grant, size);
	if (r == EAGAIN && !(flags & CDEV_NONBLOCK))
		return wait_start(q, minor, FALSE, endpt, id, grant, size);
	deadline_clear(id);
	if (r >= 0) {
		queue_retry(q);	/* the space can let writers continue */
		queue_changed(q, FALSE);
	}
	return r;
}

static ssize_t
mq_write(devminor_t minor, u64_t UNUSED(position), endpoint_t endpt,
	cp_grant_id_t grant, size_t size, int flags, cdev_id_t id)
{
	struct mq_desc *d;
	struct mq_queue *q;
	ssize_t r;
	int was_empty;

	if ((q = desc_queue(minor)) == NULL)
		return EBADF;
	d = desc_get(minor);
	if (d->d_access == O_RDONLY)
		return EBADF;
	was_empty = q->q_curmsgs == 0;
	r = do_send(q, endpt, grant, size);
	if (r == EAGAIN && !(flags & CDEV_NONBLOCK))
		return wait_start(q, minor, TRUE, endpt, id, grant, size);
	deadline_clear(id);
	if (r >= 0) {
		queue_retry(q);	/* the message can let readers continue */
		queue_changed(q, was_empty && q->q_curmsgs > 0);
	}
	return r;
}

static int
ioctl_open(struct mq_desc *d, const struct mq_open_req *req,
	endpoint_t user_endpt)
{
	struct mq_queue *q;
	int i, access, r;

	if (d->d_queue >= 0)
		return EBUSY;
	if ((r = check_name(req->name)) != OK)
		return r;
	access = req->oflag & O_ACCMODE;
	if (access != O_RDONLY && access != O_WRONLY && access != O_RDWR)
		return EINVAL;

	if ((q = queue_find(req->name)) != NULL) {
		if ((req->oflag & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL))
			return EEXIST;
		if ((r = queue_access(q, user_endpt, access)) != OK)
			return r;
	} else {
		if (!(req->oflag & O_CREAT))
			return ENOENT;
		if (req->has_attr &&
		    (req->attr.mq_maxmsg <= 0 ||
		    req->attr.mq_maxmsg > MQ_MAXMSG_MAX ||
		    req->attr.mq_msgsize <= 0 ||
		    req->attr.mq_msgsize > MQ_MSGSIZE_MAX))
			return EINVAL;
		for (i = 0; i < NR_QUEUES; i++)
			if (!queues[i].q_in_use)
				break;
		if (i == NR_QUEUES)
			return ENOSPC;
		q = &queues[i];
		memset(q, 0, sizeof(*q));
		q->q_in_use = 1;
		strlcpy(q->q_name, req->name, sizeof(q->q_name));
		q->q_uid = getnuid(user_endpt);
		q->q_gid = getngid(user_endpt);
		q->q_mode = req->mode & ACCESSPERMS;
		q->q_maxmsg = req->has_attr ? req->attr.mq_maxmsg :
		    MQ_DEF_MAXMSG;
		q->q_msgsize = req->has_attr ? req->attr.mq_msgsize :
		    MQ_DEF_MSGSIZE;
		q->q_notify_desc = -1;
		TAILQ_INIT(&q->q_msgs);
		TAILQ_INIT(&q->q_waits);
	}

	d->d_queue = q - queues;
	d->d_access = access;
	q->q_refs++;
	return OK;
}

static int
mq_ioctl(devminor_t minor, unsigned long request, endpoint_t endpt,
	cp_grant_id_t grant, int UNUSED(flags), endpoint_t user_endpt,
	cdev_id_t UNUSED(id))
{
	struct mq_open_req oreq;
	struct mq_notify_req nreq;
	struct mq_deadline_req dreq;
	struct mq_attr attr;
	struct mq_desc *d;
	struct mq_queue *q;
	uint64_t uptime, realtime;
	time_t boottime;
	int64_t ticks;
	uid_t uid;
	int r, slot, hz;

	if ((d = desc_get(minor)) == NULL)
		return ENXIO;

	switch (request) {
	case MQIOC_OPEN:
		if ((r = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)&oreq,
		    sizeof(oreq))) != OK)
			return r;
		oreq.name[sizeof(oreq.name) - 1] = '\0';
		return ioctl_open(d, &oreq, user_endpt);

	case MQIOC_UNLINK:
		if ((r = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)&oreq,
		    sizeof(oreq))) != OK)
			return r;
		oreq.name[sizeof(oreq.name) - 1] = '\0';
		if ((r = check_name(oreq.name)) != OK)
			return r;
		if ((q = queue_find(oreq.name)) == NULL)
			return ENOENT;
		uid = getnuid(user_endpt);
		if (uid != 0 && uid != q->q_uid)
			return EACCES;
		/* The name goes now; the queue goes after the last close. */
		q->q_name[0] = '\0';
		queue_free_if_unused(q);
		return OK;

	case MQIOC_GETATTR:
		if ((q = desc_queue(minor)) == NULL)
			return EBADF;
		memset(&attr, 0, sizeof(attr));
		attr.mq_maxmsg = q->q_maxmsg;
		attr.mq_msgsize = q->q_msgsize;
		attr.mq_curmsgs = q->q_curmsgs;
		return sys_safecopyto(endpt, grant, 0, (vir_bytes)&attr,
		    sizeof(attr));

	case MQIOC_NOTIFY:
		if ((q = desc_queue(minor)) == NULL)
			return EBADF;
		if ((r = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)&nreq,
		    sizeof(nreq))) != OK)
			return r;
		if (!nreq.set) {
			if (q->q_notify_desc >= 0 &&
			    q->q_notify_endpt == user_endpt)
				q->q_notify_desc = -1;
			return OK;
		}
		if (nreq.signo < 0 || nreq.signo >= _NSIG)
			return EINVAL;
		if (q->q_notify_desc >= 0)
			return EBUSY;
		q->q_notify_desc = minor;
		q->q_notify_endpt = user_endpt;
		q->q_notify_signo = nreq.signo;
		return OK;

	case MQIOC_DEADLINE:
		if ((r = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)&dreq,
		    sizeof(dreq))) != OK)
			return r;
		slot = _ENDPOINT_P(user_endpt);
		if (slot < 0 || slot >= NR_PROCS)
			return EINVAL;
		if (!dreq.valid) {
			deadlines[slot].dl_valid = FALSE;
			return OK;
		}
		deadlines[slot].dl_valid = TRUE;
		deadlines[slot].dl_desc = minor;
		/* POSIX: a time-out that is not valid is an error only if the
		 * call must wait.
		 */
		deadlines[slot].dl_bad = dreq.sec < 0 || dreq.nsec < 0 ||
		    dreq.nsec >= 1000000000L;
		if (deadlines[slot].dl_bad)
			return OK;
		if ((r = getuptime64(&uptime, &realtime, &boottime)) != OK)
			return r;
		hz = sys_hz();
		/* Round up: the call must not return before the time-out. */
		ticks = dreq.sec * hz + ((int64_t)dreq.nsec * hz + 999999999) /
		    1000000000 - (int64_t)boottime * hz;
		ticks = ticks - (int64_t)realtime + (int64_t)uptime;
		if (ticks < (int64_t)uptime)
			ticks = (int64_t)uptime;
		deadlines[slot].dl_ticks = (clock_t)ticks;
		return OK;
	}

	return ENOTTY;
}

static int
mq_cancel(devminor_t minor, endpoint_t endpt, cdev_id_t id)
{
	struct mq_queue *q;
	struct mq_wait *w;

	if ((q = desc_queue(minor)) == NULL)
		return EDONTREPLY;
	TAILQ_FOREACH(w, &q->q_waits, w_next) {
		if (w->w_desc == minor && w->w_endpt == endpt &&
		    w->w_id == id) {
			wait_end(q, w, EDONTREPLY);
			return EINTR;
		}
	}
	return EDONTREPLY;
}

static int
mq_select(devminor_t minor, unsigned int ops, endpoint_t endpt)
{
	struct mq_desc *d;
	struct mq_queue *q;
	unsigned int ready, notify;

	if ((q = desc_queue(minor)) == NULL)
		return EBADF;
	d = desc_get(minor);
	notify = ops & CDEV_NOTIFY;
	ops &= (CDEV_OP_RD | CDEV_OP_WR);
	ready = 0;
	if ((ops & CDEV_OP_RD) && q->q_curmsgs > 0)
		ready |= CDEV_OP_RD;
	if ((ops & CDEV_OP_WR) && q->q_curmsgs < q->q_maxmsg)
		ready |= CDEV_OP_WR;
	if (notify && (ops & ~ready)) {
		d->d_sel_endpt = endpt;
		d->d_sel_ops |= ops & ~ready;
	}
	return ready;
}

static void
mq_alarm(clock_t stamp)
{

	expire_timers(stamp);
}

static int
sef_cb_init(int UNUSED(type), sef_init_info_t *UNUSED(info))
{
	int i;

	for (i = 0; i < NR_WAITS; i++)
		init_timer(&waits[i].w_timer);
	chardriver_announce();
	return OK;
}

int
main(void)
{

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();
	chardriver_task(&mq_dtab);
	return 0;
}
