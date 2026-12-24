/*
 * System V message queues: msgget(2), msgctl(2), msgsnd(2) and msgrcv(2).
 *
 * Each queue keeps its messages in a list, in the order of arrival. Each
 * message is one allocated block with its type and text. A process that
 * cannot send (the queue is full) or receive (no message of the type) waits
 * in the list of its queue. After each change of the queue, the waiters get
 * a new try, in the order of arrival.
 */

#include "inc.h"

#include <sys/msg.h>

#define MSG_MNI		1024		/* most queues */
#define MSG_MAX		8192		/* most bytes in a message */
#define MSG_MNB		16384		/* bytes in a queue, by default */
#define MSG_TQL		16384		/* most messages in all queues */
#define MSG_SSZ		8		/* "segment" size, for msginfo */

#define MSG_ALLOC	0x10000		/* the queue is in use (in mode) */

struct msg {
	STAILQ_ENTRY(msg) m_next;
	long m_type;
	size_t m_size;
	char m_text[];
};

struct msgwait;

struct msq {
	struct msqid_ds ds;		/* the pointer fields are not used */
	size_t cbytes;			/* bytes of text in the queue */
	STAILQ_HEAD(, msg) msgs;
	TAILQ_HEAD(, msgwait) waiters;
};

/* A process that waits in msgsnd or msgrcv. The index is the endpoint slot. */
struct msgwait {
	struct msq *w_msq;		/* NULL: the slot does not wait */
	endpoint_t w_endpt;
	int w_rcv;			/* msgrcv, not msgsnd */
	vir_bytes w_buf;
	size_t w_size;
	long w_type;
	int w_flag;
	TAILQ_ENTRY(msgwait) w_next;
};

static struct msq msq_list[MSG_MNI];
static unsigned int msq_nr;		/* highest slot in use, plus one */
static unsigned int msg_total;		/* messages in all queues */
static struct msgwait msgwait[NR_PROCS];

static struct msq *
msq_find_key(key_t key)
{
	unsigned int i;

	for (i = 0; i < msq_nr; i++)
		if ((msq_list[i].ds.msg_perm.mode & MSG_ALLOC) &&
		    msq_list[i].ds.msg_perm._key == key)
			return &msq_list[i];
	return NULL;
}

static struct msq *
msq_find_id(int id)
{
	struct msq *mq;
	unsigned int i;

	i = IPCID_TO_IX(id);
	if (id < 0 || i >= msq_nr)
		return NULL;
	mq = &msq_list[i];
	if (!(mq->ds.msg_perm.mode & MSG_ALLOC) ||
	    mq->ds.msg_perm._seq != IPCID_TO_SEQ(id))
		return NULL;
	return mq;
}

static void
msg_reply(struct msgwait *w, int result, ssize_t size)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_type = result;
	m.m_lc_ipc_msg.ret = size;
	if (ipc_sendnb(w->w_endpt, &m) != OK)
		printf("IPC: msg reply to %d failed\n", w->w_endpt);
}

/*
 * Try to put the message at 'buf' (a long type, then 'size' bytes of text)
 * of process 'endpt' in queue 'mq'. Return OK, EAGAIN if there is no space,
 * or an error.
 */
static int
msg_try_send(struct msq *mq, endpoint_t endpt, vir_bytes buf, size_t size)
{
	struct msg *msg;
	int r;

	if (mq->cbytes + size > mq->ds.msg_qbytes || msg_total >= MSG_TQL)
		return EAGAIN;

	if ((msg = malloc(sizeof(*msg) + size)) == NULL)
		return ENOMEM;
	if ((r = sys_datacopy(endpt, buf, SELF, (vir_bytes)&msg->m_type,
	    sizeof(msg->m_type))) != OK ||
	    (size > 0 && (r = sys_datacopy(endpt, buf + sizeof(long), SELF,
	    (vir_bytes)msg->m_text, size)) != OK)) {
		free(msg);
		return EFAULT;
	}
	if (msg->m_type < 1) {
		free(msg);
		return EINVAL;
	}
	msg->m_size = size;

	STAILQ_INSERT_TAIL(&mq->msgs, msg, m_next);
	mq->cbytes += size;
	mq->ds.msg_qnum++;
	msg_total++;
	mq->ds.msg_lspid = getnpid(endpt);
	mq->ds.msg_stime = clock_time(NULL);
	return OK;
}

/*
 * Find the message that msgrcv with 'type' and 'flag' takes, as in
 * msgrcv(2): with 0, the first message; with a positive type, the first
 * message of that type; with a negative type, the first message of the
 * lowest type that is not more than the absolute value.
 */
static struct msg *
msg_select(struct msq *mq, long type)
{
	struct msg *msg, *best;

	best = NULL;
	STAILQ_FOREACH(msg, &mq->msgs, m_next) {
		if (type == 0)
			return msg;
		if (type > 0) {
			if (msg->m_type == type)
				return msg;
		} else if (msg->m_type <= -type &&
		    (best == NULL || msg->m_type < best->m_type))
			best = msg;
	}
	return best;
}

/*
 * Try to take a message from queue 'mq' for process 'endpt'. Return OK
 * and the size of the text in 'sizep', ENOMSG if no message matches, or an
 * error.
 */
static int
msg_try_receive(struct msq *mq, endpoint_t endpt, vir_bytes buf,
	size_t size, long type, int flag, ssize_t *sizep)
{
	struct msg *msg;
	size_t len;
	int r;

	if ((msg = msg_select(mq, type)) == NULL)
		return ENOMSG;

	len = msg->m_size;
	if (len > size) {
		if (!(flag & MSG_NOERROR))
			return E2BIG;
		len = size;
	}
	if ((r = sys_datacopy(SELF, (vir_bytes)&msg->m_type, endpt, buf,
	    sizeof(msg->m_type))) != OK ||
	    (len > 0 && (r = sys_datacopy(SELF, (vir_bytes)msg->m_text, endpt,
	    buf + sizeof(long), len)) != OK))
		return EFAULT;

	STAILQ_REMOVE(&mq->msgs, msg, msg, m_next);
	mq->cbytes -= msg->m_size;
	mq->ds.msg_qnum--;
	msg_total--;
	free(msg);
	mq->ds.msg_lrpid = getnpid(endpt);
	mq->ds.msg_rtime = clock_time(NULL);
	*sizep = (ssize_t)len;
	return OK;
}

static void
msg_wait_end(struct msgwait *w)
{

	TAILQ_REMOVE(&w->w_msq->waiters, w, w_next);
	w->w_msq = NULL;
}

/*
 * Give each waiter of 'mq' a new try, in the order of arrival, until no
 * waiter can continue. A send can let a receiver continue, and a receive
 * a sender, so try again after each success.
 */
static void
msg_retry(struct msq *mq)
{
	struct msgwait *w, *next;
	ssize_t len;
	int r, again;

	do {
		again = FALSE;
		for (w = TAILQ_FIRST(&mq->waiters); w != NULL; w = next) {
			next = TAILQ_NEXT(w, w_next);
			if (w->w_rcv)
				r = msg_try_receive(mq, w->w_endpt, w->w_buf,
				    w->w_size, w->w_type, w->w_flag, &len);
			else {
				r = msg_try_send(mq, w->w_endpt, w->w_buf,
				    w->w_size);
				len = 0;
			}
			if (r == EAGAIN || r == ENOMSG)
				continue;
			msg_wait_end(w);
			msg_reply(w, r, len);
			if (r == OK)
				again = TRUE;
		}
	} while (again);
}

static int
msg_suspend(struct msq *mq, message *m, int rcv)
{
	struct msgwait *w;
	int slot;

	slot = _ENDPOINT_P(m->m_source);
	assert(slot >= 0 && slot < NR_PROCS);
	w = &msgwait[slot];
	assert(w->w_msq == NULL);
	w->w_msq = mq;
	w->w_endpt = m->m_source;
	w->w_rcv = rcv;
	w->w_buf = m->m_lc_ipc_msg.buf;
	w->w_size = m->m_lc_ipc_msg.size;
	w->w_type = m->m_lc_ipc_msg.type;
	w->w_flag = m->m_lc_ipc_msg.flag;
	TAILQ_INSERT_TAIL(&mq->waiters, w, w_next);
	return SUSPEND;
}

static void
msq_remove(struct msq *mq)
{
	struct msgwait *w;
	struct msg *msg;

	while ((w = TAILQ_FIRST(&mq->waiters)) != NULL) {
		msg_wait_end(w);
		msg_reply(w, EIDRM, 0);
	}
	while ((msg = STAILQ_FIRST(&mq->msgs)) != NULL) {
		STAILQ_REMOVE_HEAD(&mq->msgs, m_next);
		free(msg);
		msg_total--;
	}
	mq->ds.msg_perm.mode &= ~MSG_ALLOC;
	while (msq_nr > 0 && !(msq_list[msq_nr - 1].ds.msg_perm.mode &
	    MSG_ALLOC))
		msq_nr--;
	if (msq_nr == 0)
		update_msg_sub(FALSE);
}

/*===========================================================================*
 *				Calls					     *
 *===========================================================================*/

int
do_msgget(message *m)
{
	struct msq *mq;
	unsigned int i, seq;
	key_t key;
	int flag;

	key = m->m_lc_ipc_msg.key;
	flag = m->m_lc_ipc_msg.flag;

	if (key != IPC_PRIVATE && (mq = msq_find_key(key)) != NULL) {
		if ((flag & IPC_CREAT) && (flag & IPC_EXCL))
			return EEXIST;
		if (!check_perm(&mq->ds.msg_perm, m->m_source, flag))
			return EACCES;
		i = mq - msq_list;
	} else {
		if (key != IPC_PRIVATE && !(flag & IPC_CREAT))
			return ENOENT;
		for (i = 0; i < MSG_MNI; i++)
			if (!(msq_list[i].ds.msg_perm.mode & MSG_ALLOC))
				break;
		if (i == MSG_MNI)
			return ENOSPC;

		mq = &msq_list[i];
		seq = mq->ds.msg_perm._seq;
		memset(mq, 0, sizeof(*mq));
		mq->ds.msg_perm._key = key;
		mq->ds.msg_perm.cuid = mq->ds.msg_perm.uid =
		    getnuid(m->m_source);
		mq->ds.msg_perm.cgid = mq->ds.msg_perm.gid =
		    getngid(m->m_source);
		mq->ds.msg_perm.mode = MSG_ALLOC | (flag & ACCESSPERMS);
		mq->ds.msg_perm._seq = (seq + 1) & 0x7fff;
		mq->ds.msg_qbytes = MSG_MNB;
		mq->ds.msg_ctime = clock_time(NULL);
		STAILQ_INIT(&mq->msgs);
		TAILQ_INIT(&mq->waiters);

		if (msq_nr == 0)
			update_msg_sub(TRUE);
		if (i >= msq_nr)
			msq_nr = i + 1;
	}

	m->m_lc_ipc_msg.id = IXSEQ_TO_IPCID(i, mq->ds.msg_perm);
	return OK;
}

int
do_msgctl(message *m)
{
	struct msqid_ds ds;
	struct msq *mq;
	uid_t uid;
	int r;

	switch (m->m_lc_ipc_msg.cmd) {
	case IPC_STAT:
	case IPC_SET:
	case IPC_RMID:
		break;
	default:
		return EINVAL;
	}
	if ((mq = msq_find_id(m->m_lc_ipc_msg.id)) == NULL)
		return EINVAL;
	uid = getnuid(m->m_source);

	switch (m->m_lc_ipc_msg.cmd) {
	case IPC_STAT:
		if (!check_perm(&mq->ds.msg_perm, m->m_source, IPC_R))
			return EACCES;
		ds = mq->ds;
		ds.msg_perm.mode &= ACCESSPERMS;
		ds._msg_first = ds._msg_last = NULL;
		ds._msg_cbytes = mq->cbytes;
		return sys_datacopy(SELF, (vir_bytes)&ds, m->m_source,
		    m->m_lc_ipc_msg.buf, sizeof(ds));

	case IPC_SET:
		if (uid != 0 && uid != mq->ds.msg_perm.uid &&
		    uid != mq->ds.msg_perm.cuid)
			return EPERM;
		if ((r = sys_datacopy(m->m_source, m->m_lc_ipc_msg.buf, SELF,
		    (vir_bytes)&ds, sizeof(ds))) != OK)
			return r;
		if (ds.msg_qbytes > mq->ds.msg_qbytes && uid != 0)
			return EPERM;
		if (ds.msg_qbytes == 0)
			return EINVAL;
		mq->ds.msg_perm.uid = ds.msg_perm.uid;
		mq->ds.msg_perm.gid = ds.msg_perm.gid;
		mq->ds.msg_perm.mode = (mq->ds.msg_perm.mode & ~ACCESSPERMS) |
		    (ds.msg_perm.mode & ACCESSPERMS);
		mq->ds.msg_qbytes = ds.msg_qbytes;
		mq->ds.msg_ctime = clock_time(NULL);
		/* More space can let senders continue. */
		msg_retry(mq);
		return OK;

	case IPC_RMID:
		if (uid != 0 && uid != mq->ds.msg_perm.uid &&
		    uid != mq->ds.msg_perm.cuid)
			return EPERM;
		msq_remove(mq);
		return OK;
	}

	return EINVAL;
}

int
do_msgsnd(message *m)
{
	struct msq *mq;
	int r;

	if ((mq = msq_find_id(m->m_lc_ipc_msg.id)) == NULL)
		return EINVAL;
	if (!check_perm(&mq->ds.msg_perm, m->m_source, IPC_W))
		return EACCES;
	if (m->m_lc_ipc_msg.size > MSG_MAX ||
	    m->m_lc_ipc_msg.size > mq->ds.msg_qbytes)
		return EINVAL;

	r = msg_try_send(mq, m->m_source, m->m_lc_ipc_msg.buf,
	    m->m_lc_ipc_msg.size);
	if (r == EAGAIN) {
		if (m->m_lc_ipc_msg.flag & IPC_NOWAIT)
			return EAGAIN;
		return msg_suspend(mq, m, FALSE);
	}
	if (r == OK)
		msg_retry(mq);
	return r;
}

int
do_msgrcv(message *m)
{
	struct msq *mq;
	ssize_t len;
	int r;

	if ((mq = msq_find_id(m->m_lc_ipc_msg.id)) == NULL)
		return EINVAL;
	if (!check_perm(&mq->ds.msg_perm, m->m_source, IPC_R))
		return EACCES;
	if ((ssize_t)m->m_lc_ipc_msg.size < 0)
		return EINVAL;

	r = msg_try_receive(mq, m->m_source, m->m_lc_ipc_msg.buf,
	    m->m_lc_ipc_msg.size, m->m_lc_ipc_msg.type, m->m_lc_ipc_msg.flag,
	    &len);
	if (r == ENOMSG) {
		if (m->m_lc_ipc_msg.flag & IPC_NOWAIT)
			return ENOMSG;
		return msg_suspend(mq, m, TRUE);
	}
	if (r != OK)
		return r;
	m->m_lc_ipc_msg.ret = len;
	/* The space can let senders continue. */
	msg_retry(mq);
	return OK;
}

/*
 * PM tells that slot 'endpt' got a signal, or ended. A waiting process
 * gets EINTR for a signal.
 */
void
msg_process_event(endpoint_t endpt, int has_exited)
{
	struct msgwait *w;
	int slot;

	slot = _ENDPOINT_P(endpt);
	if (slot < 0 || slot >= NR_PROCS)
		return;
	w = &msgwait[slot];
	if (w->w_msq == NULL || w->w_endpt != endpt)
		return;
	msg_wait_end(w);
	if (!has_exited)
		msg_reply(w, EINTR, 0);
}

static void
fill_msginfo(struct msginfo *info)
{

	memset(info, 0, sizeof(*info));
	info->msgmax = MSG_MAX;
	info->msgmni = MSG_MNI;
	info->msgmnb = MSG_MNB;
	info->msgtql = MSG_TQL;
	info->msgssz = MSG_SSZ;
	info->msgseg = MSG_TQL * MSG_MAX / MSG_SSZ;
}

/*
 * The KERN_SYSVIPC_MSG_INFO node for ipcs(1). As for semaphores, the array
 * has msgmni entries; an entry with msg_qbytes 0 is not in use.
 */
ssize_t
get_msg_mib_info(struct rmib_oldp *oldp)
{
	struct msg_sysctl_info msgsi;
	struct msqid_ds *ds;
	unsigned int i;
	ssize_t r, off;

	fill_msginfo(&msgsi.msginfo);
	if (rmib_getoldlen(oldp) == sizeof(msgsi.msginfo))
		return rmib_copyout(oldp, 0, &msgsi.msginfo,
		    sizeof(msgsi.msginfo));
	if (oldp == NULL)
		return sizeof(msgsi) + sizeof(msgsi.msgids[0]) * (MSG_MNI - 1);

	off = 0;
	for (i = 0; i < MSG_MNI; i++) {
		ds = &msq_list[i].ds;
		memset(&msgsi.msgids[0], 0, sizeof(msgsi.msgids[0]));
		if (i < msq_nr && (ds->msg_perm.mode & MSG_ALLOC)) {
			prepare_mib_perm(&msgsi.msgids[0].msg_perm,
			    &ds->msg_perm);
			msgsi.msgids[0].msg_perm.mode &= ACCESSPERMS;
			msgsi.msgids[0].msg_qnum = ds->msg_qnum;
			msgsi.msgids[0].msg_qbytes = ds->msg_qbytes;
			msgsi.msgids[0]._msg_cbytes = msq_list[i].cbytes;
			msgsi.msgids[0].msg_lspid = ds->msg_lspid;
			msgsi.msgids[0].msg_lrpid = ds->msg_lrpid;
			msgsi.msgids[0].msg_stime = ds->msg_stime;
			msgsi.msgids[0].msg_rtime = ds->msg_rtime;
			msgsi.msgids[0].msg_ctime = ds->msg_ctime;
		}
		if (off == 0)
			r = rmib_copyout(oldp, off, &msgsi, sizeof(msgsi));
		else
			r = rmib_copyout(oldp, off, &msgsi.msgids[0],
			    sizeof(msgsi.msgids[0]));
		if (r < 0)
			return r;
		off += r;
	}
	return off;
}

int
is_msg_nil(void)
{

	return msq_nr == 0;
}
