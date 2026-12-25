
/* Sending requests to VFS and handling the replies.  */

#define _SYSTEM 1

#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/config.h>
#include <minix/const.h>
#include <minix/ds.h>
#include <minix/endpoint.h>
#include <minix/minlib.h>
#include <minix/type.h>
#include <minix/ipc.h>
#include <minix/sysutil.h>
#include <minix/syslib.h>
#include <minix/type.h>
#include <minix/bitmap.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <assert.h>
#include <sys/param.h>

#include "proto.h"
#include "glo.h"
#include "util.h"
#include "region.h"
#include "sanitycheck.h"

static struct vfs_request_node {
	message			reqmsg;
	char			reqstate[VFS_REQ_STATELEN];
	void			*opaque;
	endpoint_t		who;
	int			req_id;
	vfs_callback_t		callback;
	endpoint_t		reply_to;	/* gets OK after the reply */
	struct vfs_request_node	*next;
} *first_queued, *last_queued, *active;

static unsigned int requests_made;	/* the count of requests */

static void activate(void)
{
	assert(!active);
	assert(first_queued);

	active = first_queued;
	first_queued = first_queued->next;
	if (first_queued == NULL)
		last_queued = NULL;

	if(asynsend3(VFS_PROC_NR, &active->reqmsg, AMF_NOREPLY) != OK)
		panic("VM: asynsend to VFS failed");
}

#define ID_MAX LONG_MAX

/*===========================================================================*
 *                              vfs_request_flags                           *
 *===========================================================================*/
int vfs_request_flags(int reqno, int fd, struct vmproc *vmp, u64_t offset,
	u32_t len, int flags, vfs_callback_t reply_callback, void *cbarg,
	void *state, int statelen)
{
/* Perform an asynchronous request to VFS.
 * We send a message of type VFS_VMCALL to VFS. VFS will respond
 * with message type VM_VFS_REPLY. We send the request asynchronously
 * and then handle the reply as it if were a VM_VFS_REPLY request.
 * VFS handles the requests in the order in which VM makes them: for example,
 * the write-back of a mapping comes before the close of its descriptor.
 * 'vmp' is NULL for a close that is not for one process.
 */
 	message *m;
	static int reqid = 0;
	struct vfs_request_node *reqnode;
	endpoint_t who = vmp != NULL ? vmp->vm_endpoint : NONE;

	reqid++;
	requests_made++;

	assert(statelen <= VFS_REQ_STATELEN);

	if(!SLABALLOC(reqnode)) {
		printf("vfs_request: no memory for request node\n");
		return ENOMEM;
	}

	m = &reqnode->reqmsg;
	memset(m, 0, sizeof(*m));
	m->m_type = VFS_VMCALL;
	m->VFS_VMCALL_REQ = reqno;
	m->VFS_VMCALL_FD = fd;
	m->VFS_VMCALL_REQID = reqid;
	m->VFS_VMCALL_ENDPOINT = who;
	m->VFS_VMCALL_OFFSET = offset;
	m->VFS_VMCALL_LENGTH = len;
	m->VFS_VMCALL_FLAGS = flags;

	reqnode->who = who;
	reqnode->req_id = reqid;
	reqnode->next = NULL;
	reqnode->callback = reply_callback;
	reqnode->reply_to = NONE;
	reqnode->opaque = cbarg;
	if(state) memcpy(reqnode->reqstate, state, statelen);
	if (last_queued != NULL)
		last_queued->next = reqnode;
	else
		first_queued = reqnode;
	last_queued = reqnode;

	/* Send the request message if none pending. */
	if(!active)
		activate();

	return OK;
}

/*===========================================================================*
 *                              vfs_request                                 *
 *===========================================================================*/
int vfs_request(int reqno, int fd, struct vmproc *vmp, u64_t offset, u32_t len,
	vfs_callback_t reply_callback, void *cbarg, void *state, int statelen)
{
	return vfs_request_flags(reqno, fd, vmp, offset, len, 0,
	    reply_callback, cbarg, state, statelen);
}

/*===========================================================================*
 *                              vfs_request_count                            *
 *===========================================================================*/
unsigned int vfs_request_count(void)
{
/* Return the count of the requests that VM made to VFS. A caller compares two
 * counts to find out if VM made requests in between.
 */
	return requests_made;
}

/*===========================================================================*
 *                              vfs_reply_after                              *
 *===========================================================================*/
void vfs_reply_after(endpoint_t who)
{
/* Send the reply OK to 'who' when VFS has handled the last request that VM
 * made. VFS handles the requests in order, thus also all requests before it.
 * The caller made a request after its call came in, and no request has a
 * reply for 'who' yet.
 */
	struct vfs_request_node *last = last_queued != NULL ? last_queued : active;

	assert(last != NULL);
	assert(last->reply_to == NONE);
	last->reply_to = who;
}

/*===========================================================================*
 *                              do_vfs_reply                                 *
 *===========================================================================*/
int do_vfs_reply(message *m)
{
/* VFS has handled a VM request and VFS has replied. It must be the
 * active request.
 */
 	struct vfs_request_node *orignode = active;
 	vfs_callback_t req_callback;
	void *cbarg;
	int n;
	struct vmproc *vmp;

	assert(active);
	assert(active->req_id == m->VMV_REQID);

	/* the endpoint may have exited */
	if(vm_isokendpt(m->VMV_ENDPOINT, &n) != OK)
		vmp = NULL;
	else	vmp = &vmproc[n];

	req_callback = active->callback;
	cbarg = active->opaque;
	active = NULL;

	/* Invoke requested reply-callback within VM. */
	if(req_callback) req_callback(vmp, m, cbarg, orignode->reqstate);

	/* A call waited for this request and the requests before it. */
	if(orignode->reply_to != NONE) {
		message reply;

		memset(&reply, 0, sizeof(reply));
		reply.m_type = OK;
		if((n = ipc_send(orignode->reply_to, &reply)) != OK)
			panic("VM: reply to %d after VFS failed: %d",
				orignode->reply_to, n);
	}

	SLABFREE(orignode);

	/* Send the next request message if any and not re-activated. */
	if(first_queued && !active)
		activate();

	return SUSPEND;	/* don't reply to the reply */
}

