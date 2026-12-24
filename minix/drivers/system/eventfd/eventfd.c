/*
 * The eventfd driver: /dev/eventfd. See <sys/ioc_eventfd.h> for the
 * interface.
 *
 * Minor 0 is the cloning device. Each open of it gives a new minor: an
 * event counter. VFS keeps the open file, thus fork(2) and dup(2) share the
 * counter, and the last close frees it.
 *
 * A read or write that cannot continue waits in the list of its counter,
 * until a change of the counter or a signal (cancel). The driver tries the
 * waits again in the order of arrival after each change.
 */

#include <minix/drivers.h>
#include <minix/chardriver.h>
#include <sys/ioc_eventfd.h>
#include <sys/queue.h>
#include <stdint.h>
#include <string.h>

#define CLONE_MINOR	0		/* the minor of /dev/eventfd */
#define NR_COUNTERS	1024		/* most counters, minor 1 and up */
#define NR_WAITS	256		/* most reads and writes that wait */
#define COUNT_MAX	UINT64_C(0xfffffffffffffffe)

struct efd_wait {
	int w_in_use;
	int w_write;			/* a write, not a read */
	devminor_t w_minor;
	endpoint_t w_endpt;		/* VFS, for the reply */
	cdev_id_t w_id;
	cp_grant_id_t w_grant;
	size_t w_size;
	TAILQ_ENTRY(efd_wait) w_next;
};

struct efd_counter {
	int c_in_use;
	int c_used;			/* a read or write was done */
	int c_semaphore;
	uint64_t c_count;
	TAILQ_HEAD(, efd_wait) c_waits;
	endpoint_t c_sel_endpt;		/* select(2): VFS */
	unsigned int c_sel_ops;		/* select(2): operations to tell */
};

static struct efd_counter counters[NR_COUNTERS + 1];
static struct efd_wait waits[NR_WAITS];

static int efd_open(devminor_t minor, int access, endpoint_t user_endpt);
static int efd_close(devminor_t minor);
static ssize_t efd_read(devminor_t minor, u64_t position, endpoint_t endpt,
	cp_grant_id_t grant, size_t size, int flags, cdev_id_t id);
static ssize_t efd_write(devminor_t minor, u64_t position, endpoint_t endpt,
	cp_grant_id_t grant, size_t size, int flags, cdev_id_t id);
static int efd_ioctl(devminor_t minor, unsigned long request,
	endpoint_t endpt, cp_grant_id_t grant, int flags,
	endpoint_t user_endpt, cdev_id_t id);
static int efd_cancel(devminor_t minor, endpoint_t endpt, cdev_id_t id);
static int efd_select(devminor_t minor, unsigned int ops, endpoint_t endpt);

static struct chardriver efd_dtab = {
	.cdr_open	= efd_open,
	.cdr_close	= efd_close,
	.cdr_read	= efd_read,
	.cdr_write	= efd_write,
	.cdr_ioctl	= efd_ioctl,
	.cdr_cancel	= efd_cancel,
	.cdr_select	= efd_select,
};

static struct efd_counter *
counter_get(devminor_t minor)
{

	if (minor < 1 || minor > NR_COUNTERS || !counters[minor].c_in_use)
		return NULL;
	return &counters[minor];
}

/*
 * Do a read: give the value to the grant. Return 8, EAGAIN if the counter
 * is 0, or an error.
 */
static ssize_t
do_read(struct efd_counter *c, endpoint_t endpt, cp_grant_id_t grant,
	size_t size)
{
	uint64_t value;
	int r;

	if (size < sizeof(value))
		return EINVAL;
	if (c->c_count == 0)
		return EAGAIN;
	value = c->c_semaphore ? 1 : c->c_count;
	if ((r = sys_safecopyto(endpt, grant, 0, (vir_bytes)&value,
	    sizeof(value))) != OK)
		return r;
	c->c_count -= value;
	return sizeof(value);
}

/*
 * Do a write: add the value of the grant. Return 8, EAGAIN if the counter
 * has no space for the value, or an error.
 */
static ssize_t
do_write(struct efd_counter *c, endpoint_t endpt, cp_grant_id_t grant,
	size_t size)
{
	uint64_t value;
	int r;

	if (size < sizeof(value))
		return EINVAL;
	if ((r = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)&value,
	    sizeof(value))) != OK)
		return r;
	if (value == UINT64_MAX)
		return EINVAL;
	if (value > COUNT_MAX - c->c_count)
		return EAGAIN;
	c->c_count += value;
	return sizeof(value);
}

/* Tell VFS if the select of the counter of 'minor' can continue. */
static void
counter_changed(struct efd_counter *c, devminor_t minor)
{
	unsigned int ops = 0;

	if ((c->c_sel_ops & CDEV_OP_RD) && c->c_count > 0)
		ops |= CDEV_OP_RD;
	if ((c->c_sel_ops & CDEV_OP_WR) && c->c_count < COUNT_MAX)
		ops |= CDEV_OP_WR;
	if (ops != 0) {
		chardriver_reply_select(c->c_sel_endpt, minor, ops);
		c->c_sel_ops &= ~ops;
	}
}

static void
wait_end(struct efd_counter *c, struct efd_wait *w, ssize_t r)
{

	TAILQ_REMOVE(&c->c_waits, w, w_next);
	w->w_in_use = 0;
	if (r != EDONTREPLY)
		chardriver_reply_task(w->w_endpt, w->w_id, r);
}

/*
 * Give the waits of 'c' a new try, in the order of arrival, until no wait
 * can continue.
 */
static void
counter_retry(struct efd_counter *c)
{
	struct efd_wait *w, *next;
	ssize_t r;
	int again;

	do {
		again = FALSE;
		for (w = TAILQ_FIRST(&c->c_waits); w != NULL; w = next) {
			next = TAILQ_NEXT(w, w_next);
			if (w->w_write)
				r = do_write(c, w->w_endpt, w->w_grant,
				    w->w_size);
			else
				r = do_read(c, w->w_endpt, w->w_grant,
				    w->w_size);
			if (r == EAGAIN)
				continue;
			wait_end(c, w, r);
			if (r >= 0)
				again = TRUE;
		}
	} while (again);
}

static int
wait_start(struct efd_counter *c, devminor_t minor, int write,
	endpoint_t endpt, cdev_id_t id, cp_grant_id_t grant, size_t size)
{
	struct efd_wait *w;
	int i;

	for (i = 0; i < NR_WAITS; i++)
		if (!waits[i].w_in_use)
			break;
	if (i == NR_WAITS)
		return EAGAIN;
	w = &waits[i];
	w->w_in_use = 1;
	w->w_write = write;
	w->w_minor = minor;
	w->w_endpt = endpt;
	w->w_id = id;
	w->w_grant = grant;
	w->w_size = size;
	TAILQ_INSERT_TAIL(&c->c_waits, w, w_next);
	return EDONTREPLY;
}

static int
efd_open(devminor_t minor, int UNUSED(access), endpoint_t UNUSED(user_endpt))
{
	struct efd_counter *c;
	int i;

	if (minor != CLONE_MINOR)
		return ENXIO;
	for (i = 1; i <= NR_COUNTERS; i++)
		if (!counters[i].c_in_use)
			break;
	if (i > NR_COUNTERS)
		return ENFILE;
	c = &counters[i];
	memset(c, 0, sizeof(*c));
	c->c_in_use = 1;
	TAILQ_INIT(&c->c_waits);
	return CDEV_CLONED | i;
}

static int
efd_close(devminor_t minor)
{
	struct efd_counter *c;
	struct efd_wait *w;

	if ((c = counter_get(minor)) == NULL)
		return OK;
	while ((w = TAILQ_FIRST(&c->c_waits)) != NULL)
		wait_end(c, w, EBADF);
	c->c_in_use = 0;
	return OK;
}

/* Return TRUE if a read (or a write, if 'write') of 'c' waits. */
static int
has_waits(struct efd_counter *c, int write)
{
	struct efd_wait *w;

	TAILQ_FOREACH(w, &c->c_waits, w_next)
		if (w->w_write == write)
			return TRUE;
	return FALSE;
}

static ssize_t
efd_rw(devminor_t minor, int write, endpoint_t endpt, cp_grant_id_t grant,
	size_t size, int flags, cdev_id_t id)
{
	struct efd_counter *c;
	ssize_t r;

	if ((c = counter_get(minor)) == NULL)
		return EBADF;
	c->c_used = 1;
	/* A new request waits behind the waits of the same kind. */
	r = EAGAIN;
	if (!has_waits(c, write))
		r = write ? do_write(c, endpt, grant, size) :
		    do_read(c, endpt, grant, size);
	if (r == EAGAIN && !(flags & CDEV_NONBLOCK))
		return wait_start(c, minor, write, endpt, id, grant, size);
	if (r >= 0) {
		counter_retry(c);
		counter_changed(c, minor);
	}
	return r;
}

static ssize_t
efd_read(devminor_t minor, u64_t UNUSED(position), endpoint_t endpt,
	cp_grant_id_t grant, size_t size, int flags, cdev_id_t id)
{

	return efd_rw(minor, FALSE, endpt, grant, size, flags, id);
}

static ssize_t
efd_write(devminor_t minor, u64_t UNUSED(position), endpoint_t endpt,
	cp_grant_id_t grant, size_t size, int flags, cdev_id_t id)
{

	return efd_rw(minor, TRUE, endpt, grant, size, flags, id);
}

static int
efd_ioctl(devminor_t minor, unsigned long request, endpoint_t endpt,
	cp_grant_id_t grant, int UNUSED(flags), endpoint_t UNUSED(user_endpt),
	cdev_id_t UNUSED(id))
{
	struct efd_counter *c;
	struct eventfd_init init;
	int r;

	if ((c = counter_get(minor)) == NULL)
		return EBADF;
	switch (request) {
	case EFDIOC_INIT:
		if (c->c_used)
			return EBUSY;
		if ((r = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)&init,
		    sizeof(init))) != OK)
			return r;
		if (init.initval > COUNT_MAX)
			return EINVAL;
		c->c_count = init.initval;
		c->c_semaphore = init.semaphore != 0;
		c->c_used = 1;
		return OK;
	default:
		return ENOTTY;
	}
}

static int
efd_cancel(devminor_t minor, endpoint_t endpt, cdev_id_t id)
{
	struct efd_counter *c;
	struct efd_wait *w;

	if ((c = counter_get(minor)) == NULL)
		return EDONTREPLY;
	TAILQ_FOREACH(w, &c->c_waits, w_next) {
		if (w->w_endpt == endpt && w->w_id == id) {
			wait_end(c, w, EDONTREPLY);
			return EINTR;
		}
	}
	return EDONTREPLY;
}

static int
efd_select(devminor_t minor, unsigned int ops, endpoint_t endpt)
{
	struct efd_counter *c;
	unsigned int ready, notify;

	if ((c = counter_get(minor)) == NULL)
		return EBADF;
	notify = ops & CDEV_NOTIFY;
	ops &= (CDEV_OP_RD | CDEV_OP_WR);
	ready = 0;
	if ((ops & CDEV_OP_RD) && c->c_count > 0)
		ready |= CDEV_OP_RD;
	if ((ops & CDEV_OP_WR) && c->c_count < COUNT_MAX)
		ready |= CDEV_OP_WR;
	if (notify && (ops & ~ready)) {
		c->c_sel_endpt = endpt;
		c->c_sel_ops |= ops & ~ready;
	}
	return ready;
}

static int
sef_cb_init(int UNUSED(type), sef_init_info_t *UNUSED(info))
{

	chardriver_announce();
	return OK;
}

int
main(void)
{

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();
	chardriver_task(&efd_dtab);
	return 0;
}
