/*
 * The event device of devman, /dev/devctl (as devctl(4) of FreeBSD).
 *
 * devman puts a line of text in a queue for each change of the device tree:
 *
 *   ADD <path> 0x<device id>
 *   REMOVE <path> 0x<device id>
 *
 * Each read(2) gives one event and a newline. A read waits until an event
 * comes, unless the descriptor has O_NONBLOCK; select(2) tells when an event
 * is queued. The device has one reader at a time (devmand): a second open
 * fails with EBUSY. The queue keeps the events from the boot until the
 * reader reads them, so the reader also gets the devices that devman added
 * before it opened the device. When the queue is full, devman removes the
 * oldest event.
 */
#include <minix/drivers.h>
#include <minix/chardriver.h>
#include <sys/queue.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "devman.h"
#include "proto.h"

#define DEVCTL_MAX_EVENTS	1000

struct devctl_event {
	char text[DEVMAN_STRING_LEN + 1];	/* with the newline */
	size_t len;
	STAILQ_ENTRY(devctl_event) next;
};

static STAILQ_HEAD(, devctl_event) queue = STAILQ_HEAD_INITIALIZER(queue);
static unsigned int queued;

static int is_open;

/* The read that waits for an event (endpt NONE: no read waits). */
static struct {
	endpoint_t endpt;
	cdev_id_t id;
	cp_grant_id_t grant;
	size_t size;
} reader = { NONE, 0, GRANT_INVALID, 0 };

/* The endpoint that waits for a select notification (NONE: none). */
static endpoint_t select_endpt = NONE;

static int devctl_open(devminor_t minor, int access, endpoint_t user_endpt);
static int devctl_close(devminor_t minor);
static ssize_t devctl_read(devminor_t minor, u64_t position,
	endpoint_t endpt, cp_grant_id_t grant, size_t size, int flags,
	cdev_id_t id);
static int devctl_cancel(devminor_t minor, endpoint_t endpt, cdev_id_t id);
static int devctl_select(devminor_t minor, unsigned int ops,
	endpoint_t endpt);

const struct chardriver devctl_tab = {
	.cdr_open	= devctl_open,
	.cdr_close	= devctl_close,
	.cdr_read	= devctl_read,
	.cdr_cancel	= devctl_cancel,
	.cdr_select	= devctl_select,
};

/*
 * Copy the oldest event to the grant of a read, and remove it from the
 * queue. Return the number of bytes or an error.
 */
static ssize_t
devctl_copy(endpoint_t endpt, cp_grant_id_t grant, size_t size)
{
	struct devctl_event *ev;
	size_t len;
	int r;

	ev = STAILQ_FIRST(&queue);
	len = ev->len < size ? ev->len : size;
	if ((r = sys_safecopyto(endpt, grant, 0, (vir_bytes)ev->text,
	    len)) != OK)
		return r;
	STAILQ_REMOVE_HEAD(&queue, next);
	queued--;
	free(ev);
	return len;
}

/*
 * Queue the event TEXT, and give it to a read or a select that waits.
 */
void
devctl_post(const char *text)
{
	struct devctl_event *ev, *old;
	ssize_t r;

	if ((ev = malloc(sizeof(*ev))) == NULL) {
		printf("devman: no memory for the event \"%s\"\n", text);
		return;
	}
	strlcpy(ev->text, text, sizeof(ev->text) - 1);
	ev->len = strlen(ev->text);
	ev->text[ev->len++] = '\n';

	if (queued == DEVCTL_MAX_EVENTS) {
		old = STAILQ_FIRST(&queue);
		STAILQ_REMOVE_HEAD(&queue, next);
		queued--;
		free(old);
	}
	STAILQ_INSERT_TAIL(&queue, ev, next);
	queued++;

	if (reader.endpt != NONE) {
		r = devctl_copy(reader.endpt, reader.grant, reader.size);
		chardriver_reply_task(reader.endpt, reader.id, r);
		reader.endpt = NONE;
	} else if (select_endpt != NONE) {
		chardriver_reply_select(select_endpt, 0, CDEV_OP_RD);
		select_endpt = NONE;
	}
}

static int
devctl_open(devminor_t minor, int access, endpoint_t __unused user_endpt)
{
	if (minor != 0)
		return ENXIO;
	if (access & CDEV_W_BIT)
		return EACCES;
	if (is_open)
		return EBUSY;
	is_open = 1;
	return OK;
}

static int
devctl_close(devminor_t __unused minor)
{
	is_open = 0;
	select_endpt = NONE;
	return OK;
}

static ssize_t
devctl_read(devminor_t __unused minor, u64_t __unused position,
	endpoint_t endpt, cp_grant_id_t grant, size_t size, int flags,
	cdev_id_t id)
{
	if (size == 0)
		return 0;
	if (!STAILQ_EMPTY(&queue))
		return devctl_copy(endpt, grant, size);
	if (flags & CDEV_NONBLOCK)
		return EAGAIN;
	if (reader.endpt != NONE)
		return EIO;	/* VFS sends one read at a time */

	reader.endpt = endpt;
	reader.id = id;
	reader.grant = grant;
	reader.size = size;
	return EDONTREPLY;
}

static int
devctl_cancel(devminor_t __unused minor, endpoint_t endpt, cdev_id_t id)
{
	if (reader.endpt == endpt && reader.id == id) {
		reader.endpt = NONE;
		return EINTR;
	}
	return EDONTREPLY;
}

static int
devctl_select(devminor_t __unused minor, unsigned int ops, endpoint_t endpt)
{
	unsigned int ready = 0;

	if ((ops & CDEV_OP_RD) && !STAILQ_EMPTY(&queue))
		ready |= CDEV_OP_RD;
	if ((ops & CDEV_OP_RD) && !ready && (ops & CDEV_NOTIFY))
		select_endpt = endpt;
	return ready;
}
