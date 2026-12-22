/*
 * The main program of a file server with threads: the threads of a receive
 * pool (docs/service-threads.md) receive the requests of VFS, do them and
 * reply. The kernel gives a request to the thread on the CPU of the sender,
 * thus the requests run at the same time on all CPUs.
 *
 * The leader (the first thread) does the mount, the unmount, the change of
 * the driver and the messages that are not requests of VFS. The thread that
 * received such a request waits for the leader, and then replies: the kernel
 * gives a reply to the thread of VFS whose request the sender received.
 */
#include "fsdriver.h"

/* What a thread of the pool wants from the leader. */
enum work {
	WORK_NONE,
	WORK_REQUEST,		/* do the request in 'm', give the reply in 'm' */
	WORK_MESSAGE,		/* do the message in 'm', which has no reply */
	WORK_REPLY		/* send the reply in 'm' to VFS */
};

/* The thread waits for the leader: one item for each thread is sufficient. */
static struct pool_work {
	volatile enum work	work;
	message			m;
	int			status;	/* the status of the receive */
	endpoint_t		thread;
} works[FSDRIVER_MAX_THREADS];

static const struct fsdriver *pool_fdp;
static endpoint_t leader;

/* Give work to the leader, and wait until it is done. */
static void
to_leader(struct pool_work *wp, enum work work, message *m, int status)
{

	wp->m = *m;
	wp->status = status;
	wp->thread = fsdriver_thread_self();
	__sync_synchronize();
	wp->work = work;
	(void)ipc_notify(leader);
	while (wp->work != WORK_NONE)
		fsdriver_park();
	__sync_synchronize();
	*m = wp->m;
}

/* Tell what a thread of the pool must give to the leader. */
static enum work
leader_work(const message *m, int status)
{

	if (is_ipc_notify(status) || m->m_source != VFS_PROC_NR ||
	    IS_CDEV_RQ(m->m_type))
		return WORK_MESSAGE;
	switch (TRNS_DEL_ID(m->m_type)) {
	case REQ_READSUPER:
	case REQ_UNMOUNT:
	case REQ_NEW_DRIVER:
		return WORK_REQUEST;
	default:
		return WORK_NONE;
	}
}

static void __dead
pool_thread(void *arg)
{
	struct pool_work *wp = &works[(uintptr_t)arg];
	message m, reply;
	enum work work;
	int r, status, has_reply = FALSE;

	for (;;) {
		if (has_reply) {
			/* The call uses one buffer for the two messages. */
			m = reply;
			has_reply = FALSE;
			r = _ipc_pool_replyrec(VFS_PROC_NR, &m, &status);
			if (r != OK && r != EINTR) {
				/*
				 * VFS sent the request with SENDA, and does not
				 * wait for a message now.
				 */
				to_leader(wp, WORK_REPLY, &reply, 0);
				continue;
			}
		} else
			r = _ipc_pool_receive(ANY, &m, &status);
		if (r == EINTR)
			continue;
		if (r != OK)
			panic("fsdriver: the pool receive gives %d", r);

		work = leader_work(&m, status);
		if (work == WORK_NONE)
			fsdriver_call(pool_fdp, &m, &reply);
		else {
			to_leader(wp, work, &m, status);
			reply = m;
		}
		has_reply = (work != WORK_MESSAGE);
	}
}

/* Do the work that the threads gave to the leader. */
static void
pool_works(void)
{
	struct pool_work *wp;
	message m;
	int r;

	for (wp = works; wp < &works[FSDRIVER_MAX_THREADS]; wp++) {
		if (wp->work == WORK_NONE)
			continue;
		__sync_synchronize();
		m = wp->m;
		switch (wp->work) {
		case WORK_REQUEST:
			fsdriver_call(pool_fdp, &m, &wp->m);
			break;
		case WORK_MESSAGE:
			/* A signal of RS (SIGTERM), a ping or another message. */
			if (!sef_handle_message(&m, wp->status))
				fsdriver_process(pool_fdp, &m, wp->status,
				    FALSE);
			break;
		default:
			if ((r = asynsend(VFS_PROC_NR, &m)) != OK)
				printf("fsdriver: sending reply failed (%d)\n",
				    r);
			break;
		}
		__sync_synchronize();
		wp->work = WORK_NONE;
		fsdriver_unpark(wp->thread);
	}
}

/*
 * Main program of a file server with 'nthreads' threads. The server must permit
 * calls of its functions from more than one thread at a time; it can use
 * fsdriver_lock_shared() and fsdriver_lock_exclusive(). Without support for
 * threads on the architecture, the leader does all requests.
 */
void
fsdriver_task_threads(struct fsdriver * fdp, unsigned int nthreads)
{

#ifdef __x86_64__
	pool_fdp = fdp;
	leader = sef_self();
	fsdriver_threads_start(nthreads, pool_thread);
	fsdriver_threaded = TRUE;
#endif
	fsdriver_loop(fdp, pool_works);
}
