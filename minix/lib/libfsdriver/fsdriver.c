
#include "fsdriver.h"

/* Library-local variables. */
dev_t fsdriver_device;
ino_t fsdriver_root;
int fsdriver_mounted = FALSE;
int fsdriver_threaded = FALSE;	/* threads do the requests (pool.c) */

static int fsdriver_running;

/*
 * Do a file system request from VFS, and make the reply.
 */
void
fsdriver_call(const struct fsdriver * __restrict fdp,
	const message * __restrict m_in, message * __restrict m_out)
{
	unsigned int call_nr;
	int r, transid;

	transid = TRNS_GET_ID(m_in->m_type);
	call_nr = TRNS_DEL_ID(m_in->m_type);

	memset(m_out, 0, sizeof(*m_out));

	if (fsdriver_mounted || call_nr == REQ_READSUPER) {
		call_nr -= FS_BASE;	/* unsigned; wrapping is intended */

		if (call_nr < NREQS && fsdriver_callvec[call_nr] != NULL)
			r = (fsdriver_callvec[call_nr])(fdp, m_in, m_out);
		else
			r = ENOSYS;
	} else
		r = EINVAL;

	m_out->m_type = TRNS_ADD_ID(r, transid);
}

/*
 * Process an incoming VFS request, and send a reply.  If the message is not
 * a file system request from VFS, pass it on to the generic message handler.
 * Multithreaded file systems should indicate that the reply is to be sent to
 * VFS asynchronously.
 */
void
fsdriver_process(const struct fsdriver * __restrict fdp,
	const message * __restrict m_ptr, int ipc_status, int asyn_reply)
{
	message m_out;
	int r;

	/*
	 * Is this a file system request at all? A file server can also be a
	 * character driver (for example devman with /dev/devctl): VFS then
	 * sends it character device requests too.
	 */
	if (is_ipc_notify(ipc_status) || m_ptr->m_source != VFS_PROC_NR ||
	    IS_CDEV_RQ(m_ptr->m_type)) {
		if (fdp->fdr_other != NULL)
			fdp->fdr_other(m_ptr, ipc_status);

		return; /* do not send a reply */
	}

	fsdriver_call(fdp, m_ptr, &m_out);

	if (asyn_reply)
		r = asynsend(m_ptr->m_source, &m_out);
	else
		r = ipc_send(m_ptr->m_source, &m_out);

	if (r != OK)
		printf("fsdriver: sending reply failed (%d)\n", r);

	if (fdp->fdr_postcall != NULL)
		fdp->fdr_postcall();
}

/*
 * Terminate the file server as soon as the file system has been unmounted.
 */
void
fsdriver_terminate(void)
{

	fsdriver_running = FALSE;

	sef_cancel();
}

/*
 * Receive messages and process them, until the file server stops. Call
 * 'before', if any, before each receive.
 */
void
fsdriver_loop(const struct fsdriver * fdp, void (*before)(void))
{
	message mess;
	int r, ipc_status;

	fsdriver_running = TRUE;

	while (fsdriver_running || fsdriver_mounted) {
		if (before != NULL) {
			before();
			if (!fsdriver_running && !fsdriver_mounted)
				break;
		}

		if ((r = sef_receive_status(ANY, &mess, &ipc_status)) != OK) {
			if (r == EINTR)
				continue;	/* sef_cancel() was called */

			panic("fsdriver: sef_receive_status failed: %d", r);
		}

		fsdriver_process(fdp, &mess, ipc_status, FALSE /*asyn_reply*/);
	}
}

/*
 * Main program of a file server without threads.
 */
void
fsdriver_task(struct fsdriver * fdp)
{

	fsdriver_loop(fdp, NULL);
}
