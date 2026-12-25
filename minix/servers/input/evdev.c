/*
 * The evdev devices of the input server (/dev/input/eventN), as FreeBSD and
 * Linux have them. Each keyboard, mouse and tablet slot has one evdev device.
 * The server converts the HID events of the drivers to evdev events and
 * gives them in struct input_event of <dev/evdev/input.h>.
 *
 * A device has one open at a time. The events of one report of a driver
 * (the driver marks all but the last one with INPUT_FLAG_MORE) end with a
 * SYN_REPORT, and a reader gets them only after the SYN_REPORT. When the
 * queue is full, the server empties it and queues SYN_DROPPED: the reader
 * then reads the state again with the ioctls (EVIOCGKEY, EVIOCGLED,
 * EVIOCGABS), as evdev specifies.
 */
#include <minix/drivers.h>
#include <minix/chardriver.h>
#include <minix/ds.h>
#include <sys/ioctl.h>
#include <sys/time.h>

/* <minix/input.h> and <dev/evdev/input.h> both have struct input_event. */
#define input_event minix_input_event
#include "input.h"
#undef input_event

#include <dev/evdev/input.h>

#include "evdev_keys.h"

#define EVDEV_BUFSIZE	256		/* events in the queue of a device */
#define EVDEV_NBUTTONS	8		/* buttons of a mouse or a tablet */

/* The repeat delay and period of a keyboard (EVIOCGREP), in ms. */
#define EVDEV_REP_DELAY		250
#define EVDEV_REP_PERIOD	33

struct evdev {
	int opened;			/* has a process opened the device? */
	int grabbed;			/* does the process hold EVIOCGRAB? */
	int clock;			/* CLOCK_REALTIME or CLOCK_MONOTONIC */
	struct input_event buf[EVDEV_BUFSIZE];	/* event queue */
	unsigned int tail;		/* first event in the queue */
	unsigned int count;		/* events in the queue */
	unsigned int ready;		/* events up to the last SYN_REPORT */
	int suspended;			/* is a process suspended on a read? */
	endpoint_t caller;		/* endpoint for suspended read */
	cp_grant_id_t grant;		/* grant for suspended read */
	size_t size;			/* size of suspended read */
	cdev_id_t req_id;		/* request ID for suspended read */
	endpoint_t selector;		/* read-selecting endpoint, or NONE */
	uint8_t keys[KEY_CNT / 8];	/* keys and buttons that are down */
	int32_t abs[2];			/* ABS_X and ABS_Y */
};

enum evdev_kind { EVDEV_KBD, EVDEV_MOUSE, EVDEV_TABLET };

static struct evdev evdevs[EVDEV_MINORS];

/* The evdev codes of the buttons of the HID button page (1 to 8). */
static const uint16_t evdev_buttons[EVDEV_NBUTTONS] = {
	BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE,
	BTN_EXTRA, BTN_FORWARD, BTN_BACK, BTN_TASK
};

/* The buffer of the bit and string ioctls (at most IOCPARM_MASK bytes). */
static uint8_t ioctl_buf[IOCPARM_MASK + 1];

#define evbit_set(map, bit)	((map)[(bit) / 8] |= 1 << ((bit) % 8))
#define evbit_clear(map, bit)	((map)[(bit) / 8] &= ~(1 << ((bit) % 8)))
#define evbit_test(map, bit)	(((map)[(bit) / 8] >> ((bit) % 8)) & 1)

/*
 * Tell if a minor is the minor of an evdev device.
 */
int
evdev_minor(devminor_t minor)
{
	return minor >= EVDEV0_MINOR && minor < EVDEV0_MINOR + EVDEV_MINORS;
}

/*
 * The kind of an evdev device, from its index.
 */
static enum evdev_kind
evdev_kind(int idx)
{
	if (idx < KBD_MINORS)
		return EVDEV_KBD;
	if (idx < KBD_MINORS + MOUSE_MINORS)
		return EVDEV_MOUSE;
	return EVDEV_TABLET;
}

/*
 * The input device slot of an evdev device, from its index.
 */
static struct input_dev *
evdev_slot(int idx)
{
	switch (evdev_kind(idx)) {
	case EVDEV_KBD:
		return &devs[FIRST_KBD_DEV + idx];
	case EVDEV_MOUSE:
		return &devs[FIRST_MOUSE_DEV + idx - KBD_MINORS];
	default:
		return &devs[FIRST_TABLET_DEV + idx - KBD_MINORS -
		    MOUSE_MINORS];
	}
}

/*
 * The index of the evdev device of an input device slot, or -1 for a
 * multiplexer.
 */
static int
evdev_index(int id)
{
	if (id >= FIRST_KBD_DEV && id <= LAST_KBD_DEV)
		return id - FIRST_KBD_DEV;
	if (id >= FIRST_MOUSE_DEV && id <= LAST_MOUSE_DEV)
		return KBD_MINORS + id - FIRST_MOUSE_DEV;
	if (id >= FIRST_TABLET_DEV && id <= LAST_TABLET_DEV)
		return KBD_MINORS + MOUSE_MINORS + id - FIRST_TABLET_DEV;
	return -1;
}

void
evdev_init(void)
{
	int i;

	memset(evdevs, 0, sizeof(evdevs));
	for (i = 0; i < EVDEV_MINORS; i++) {
		evdevs[i].selector = NONE;
		evdevs[i].clock = CLOCK_REALTIME;
	}
}

int
evdev_open(devminor_t minor)
{
	struct evdev *ev = &evdevs[minor - EVDEV0_MINOR];

	/* A slot without a driver is not a device (as the other input
	 * devices): libudev and the X server find only the real devices. */
	if (evdev_slot(minor - EVDEV0_MINOR)->owner == NONE)
		return ENXIO;
	if (ev->opened)
		return EBUSY;

	ev->opened = TRUE;
	ev->grabbed = FALSE;
	ev->clock = CLOCK_REALTIME;
	ev->tail = ev->count = ev->ready = 0;
	return OK;
}

int
evdev_close(devminor_t minor)
{
	struct evdev *ev = &evdevs[minor - EVDEV0_MINOR];

	if (!ev->opened)
		return EINVAL;

	ev->opened = FALSE;
	ev->grabbed = FALSE;
	ev->tail = ev->count = ev->ready = 0;
	return OK;
}

/*
 * Copy up to the given number of ready events to a reader, and return the
 * number of bytes or an error.
 */
static ssize_t
evdev_copy(struct evdev *ev, endpoint_t endpt, cp_grant_id_t grant,
	size_t size)
{
	unsigned int n, i, first, chunk;
	size_t done;
	int r;

	n = size / sizeof(struct input_event);
	if (n > ev->ready)
		n = ev->ready;

	done = 0;
	for (i = 0; i < n; i += chunk) {
		/* Copy the part up to the end of the ring at once. */
		first = (ev->tail + i) % EVDEV_BUFSIZE;
		chunk = MIN(n - i, EVDEV_BUFSIZE - first);
		if ((r = sys_safecopyto(endpt, grant, done,
		    (vir_bytes)&ev->buf[first],
		    chunk * sizeof(ev->buf[0]))) != OK)
			return r;
		done += chunk * sizeof(ev->buf[0]);
	}

	ev->tail = (ev->tail + n) % EVDEV_BUFSIZE;
	ev->count -= n;
	ev->ready -= n;
	return done;
}

ssize_t
evdev_read(devminor_t minor, endpoint_t endpt, cp_grant_id_t grant,
	size_t size, int flags, cdev_id_t id)
{
	struct evdev *ev = &evdevs[minor - EVDEV0_MINOR];

	if (ev->suspended)
		return EIO;
	if (size < sizeof(struct input_event))
		return EINVAL;

	if (ev->ready == 0) {
		if (flags & CDEV_NONBLOCK)
			return EAGAIN;

		ev->suspended = TRUE;
		ev->caller = endpt;
		ev->grant = grant;
		ev->size = size;
		ev->req_id = id;
		return EDONTREPLY;
	}

	return evdev_copy(ev, endpt, grant, size);
}

/*
 * Write events to a device: EV_LED events set the LEDs of a keyboard.
 */
ssize_t
evdev_write(devminor_t minor, endpoint_t endpt, cp_grant_id_t grant,
	size_t size)
{
	int idx = minor - EVDEV0_MINOR;
	struct input_dev *slot = evdev_slot(idx);
	struct input_event e;
	unsigned int mask;
	size_t off;
	int r, bit;

	mask = slot->leds;
	for (off = 0; off + sizeof(e) <= size; off += sizeof(e)) {
		if ((r = sys_safecopyfrom(endpt, grant, off, (vir_bytes)&e,
		    sizeof(e))) != OK)
			return r;
		if (e.type != EV_LED || evdev_kind(idx) != EVDEV_KBD)
			continue;
		switch (e.code) {
		case LED_NUML:		bit = INPUT_LED_NUMLOCK; break;
		case LED_CAPSL:		bit = INPUT_LED_CAPSLOCK; break;
		case LED_SCROLLL:	bit = INPUT_LED_SCROLLLOCK; break;
		default:		continue;
		}
		if (e.value)
			mask |= 1 << bit;
		else
			mask &= ~(1 << bit);
	}
	if (mask != slot->leds)
		input_set_leds(slot->minor, mask);
	return off;
}

/*
 * Fill the bits of an event type of a device.
 */
static void
evdev_bits(int idx, int type, uint8_t *map)
{
	enum evdev_kind kind = evdev_kind(idx);
	int i;

	switch (type) {
	case 0:
		evbit_set(map, EV_SYN);
		evbit_set(map, EV_KEY);
		if (kind == EVDEV_KBD) {
			evbit_set(map, EV_LED);
			evbit_set(map, EV_REP);
		} else if (kind == EVDEV_MOUSE)
			evbit_set(map, EV_REL);
		else
			evbit_set(map, EV_ABS);
		break;
	case EV_KEY:
		if (kind == EVDEV_KBD) {
			for (i = 0; i < 256; i++)
				if (evdev_hid_keys[i] != KEY_RESERVED)
					evbit_set(map, evdev_hid_keys[i]);
		} else {
			for (i = 0; i < EVDEV_NBUTTONS; i++)
				evbit_set(map, evdev_buttons[i]);
		}
		break;
	case EV_REL:
		if (kind == EVDEV_MOUSE) {
			evbit_set(map, REL_X);
			evbit_set(map, REL_Y);
		}
		break;
	case EV_ABS:
		if (kind == EVDEV_TABLET) {
			evbit_set(map, ABS_X);
			evbit_set(map, ABS_Y);
		}
		break;
	case EV_LED:
		if (kind == EVDEV_KBD) {
			evbit_set(map, LED_NUML);
			evbit_set(map, LED_CAPSL);
			evbit_set(map, LED_SCROLLL);
		}
		break;
	}
}

/*
 * Copy the result of an ioctl with a variable length: the data, then zeros
 * up to the length of the caller.
 */
static int
evdev_copy_var(endpoint_t endpt, cp_grant_id_t grant, size_t len)
{
	if (len == 0)
		return OK;
	return sys_safecopyto(endpt, grant, 0, (vir_bytes)ioctl_buf, len);
}

int
evdev_ioctl(devminor_t minor, unsigned long request, endpoint_t endpt,
	cp_grant_id_t grant)
{
	int idx = minor - EVDEV0_MINOR;
	struct evdev *ev = &evdevs[idx];
	struct input_dev *slot = evdev_slot(idx);
	enum evdev_kind kind = evdev_kind(idx);
	struct input_absinfo abs;
	struct input_id iid;
	unsigned int rep[2];
	unsigned long cmd;
	size_t len;
	int val, r, i;

	switch (request) {
	case EVIOCGVERSION:
		val = EV_VERSION;
		return sys_safecopyto(endpt, grant, 0, (vir_bytes)&val,
		    sizeof(val));

	case EVIOCGID:
		memset(&iid, 0, sizeof(iid));
		if (!strncmp(slot->label, "pckbd", 5))
			iid.bustype = BUS_I8042;
		else if (!strncmp(slot->label, "xhci", 4))
			iid.bustype = BUS_USB;
		else
			iid.bustype = BUS_HOST;
		return sys_safecopyto(endpt, grant, 0, (vir_bytes)&iid,
		    sizeof(iid));

	case EVIOCGREP:
		if (kind != EVDEV_KBD)
			return ENOTTY;
		rep[0] = EVDEV_REP_DELAY;
		rep[1] = EVDEV_REP_PERIOD;
		return sys_safecopyto(endpt, grant, 0, (vir_bytes)rep,
		    sizeof(rep));

	case EVIOCSREP:
		/* The driver repeats the keys at its own rate. */
		return kind == EVDEV_KBD ? OK : ENOTTY;

	case _IOWINT_TO_IOW(EVIOCGRAB):
		if ((r = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)&val,
		    sizeof(val))) != OK)
			return r;
		if (val) {
			if (ev->grabbed)
				return EBUSY;
			ev->grabbed = TRUE;
		} else {
			if (!ev->grabbed)
				return EINVAL;
			ev->grabbed = FALSE;
		}
		return OK;

	case EVIOCSCLOCKID:
		if ((r = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)&val,
		    sizeof(val))) != OK)
			return r;
		if (val != CLOCK_REALTIME && val != CLOCK_MONOTONIC)
			return EINVAL;
		ev->clock = val;
		return OK;
	}

	/* The ioctls with a length or an index in the command. */
	cmd = IOCBASECMD(request);
	len = IOCPARM_LEN(request);
	memset(ioctl_buf, 0, len);

	if (cmd == IOCBASECMD(EVIOCGNAME(0))) {
		snprintf((char *)ioctl_buf, len, "MINIX-CS %s %s",
		    slot->label, kind == EVDEV_KBD ? "keyboard" :
		    kind == EVDEV_MOUSE ? "mouse" : "tablet");
		return evdev_copy_var(endpt, grant, len);
	}
	if (cmd == IOCBASECMD(EVIOCGPHYS(0))) {
		strlcpy((char *)ioctl_buf, slot->label, len);
		return evdev_copy_var(endpt, grant, len);
	}
	if (cmd == IOCBASECMD(EVIOCGUNIQ(0)) ||
	    cmd == IOCBASECMD(EVIOCGPROP(0)) ||
	    cmd == IOCBASECMD(EVIOCGSW(0)) ||
	    cmd == IOCBASECMD(EVIOCGSND(0)))
		return evdev_copy_var(endpt, grant, len);
	if (cmd == IOCBASECMD(EVIOCGKEY(0))) {
		memcpy(ioctl_buf, ev->keys, MIN(len, sizeof(ev->keys)));
		return evdev_copy_var(endpt, grant, len);
	}
	if (cmd == IOCBASECMD(EVIOCGLED(0))) {
		if (kind == EVDEV_KBD && len > 0) {
			if (slot->leds & (1 << INPUT_LED_NUMLOCK))
				evbit_set(ioctl_buf, LED_NUML);
			if (slot->leds & (1 << INPUT_LED_CAPSLOCK))
				evbit_set(ioctl_buf, LED_CAPSL);
			if (slot->leds & (1 << INPUT_LED_SCROLLLOCK))
				evbit_set(ioctl_buf, LED_SCROLLL);
		}
		return evdev_copy_var(endpt, grant, len);
	}
	for (i = 0; i < EV_CNT; i++) {
		if (cmd == IOCBASECMD(EVIOCGBIT(i, 0))) {
			/* The largest map is EV_KEY: KEY_CNT bits. */
			if (len < KEY_CNT / 8) {
				static uint8_t map[KEY_CNT / 8];

				memset(map, 0, sizeof(map));
				evdev_bits(idx, i, map);
				memcpy(ioctl_buf, map, len);
			} else
				evdev_bits(idx, i, ioctl_buf);
			return evdev_copy_var(endpt, grant, len);
		}
	}
	for (i = 0; i < ABS_CNT; i++) {
		if (request == EVIOCGABS(i)) {
			if (kind != EVDEV_TABLET || (i != ABS_X && i != ABS_Y))
				return EINVAL;
			memset(&abs, 0, sizeof(abs));
			abs.value = ev->abs[i];
			abs.minimum = 0;
			abs.maximum = INPUT_ABS_MAX;
			return sys_safecopyto(endpt, grant, 0, (vir_bytes)&abs,
			    sizeof(abs));
		}
		if (request == EVIOCSABS(i))
			return EINVAL;
	}

	return ENOTTY;
}

int
evdev_cancel(devminor_t minor, endpoint_t endpt, cdev_id_t id)
{
	struct evdev *ev = &evdevs[minor - EVDEV0_MINOR];

	if (ev->suspended && ev->caller == endpt && ev->req_id == id) {
		ev->suspended = FALSE;
		return EINTR;
	}
	return EDONTREPLY;
}

int
evdev_select(devminor_t minor, unsigned int ops, endpoint_t endpt)
{
	struct evdev *ev = &evdevs[minor - EVDEV0_MINOR];
	int ready_ops = 0;

	if (ops & CDEV_OP_RD) {
		if (ev->suspended || ev->ready > 0)
			ready_ops |= CDEV_OP_RD;
		else if (ops & CDEV_NOTIFY)
			ev->selector = endpt;
	}
	if (ops & CDEV_OP_WR)
		ready_ops |= CDEV_OP_WR;
	return ready_ops;
}

/*
 * Queue one event. When the queue is full, empty it and queue SYN_DROPPED.
 */
static void
evdev_push(struct evdev *ev, int type, int code, int value)
{
	struct input_event *e;
	struct timeval tv;
	uint64_t ticks, realtime;
	time_t boottime;
	u32_t hz = sys_hz();

	if (ev->count == EVDEV_BUFSIZE) {
		ev->tail = ev->count = ev->ready = 0;
		evdev_push(ev, EV_SYN, SYN_DROPPED, 0);
		ev->ready = ev->count;
	}

	getuptime64(&ticks, &realtime, &boottime);
	if (ev->clock == CLOCK_MONOTONIC) {
		tv.tv_sec = ticks / hz;
		tv.tv_usec = (ticks % hz) * 1000000 / hz;
	} else {
		tv.tv_sec = boottime + realtime / hz;
		tv.tv_usec = (realtime % hz) * 1000000 / hz;
	}

	e = &ev->buf[(ev->tail + ev->count) % EVDEV_BUFSIZE];
	e->time = tv;
	e->type = type;
	e->code = code;
	e->value = value;
	ev->count++;
}

/*
 * End a report: queue SYN_REPORT, and give the events to a waiting reader.
 */
static void
evdev_sync(struct evdev *ev, int idx)
{
	ssize_t r;

	evdev_push(ev, EV_SYN, SYN_REPORT, 0);
	ev->ready = ev->count;

	if (ev->suspended) {
		r = evdev_copy(ev, ev->caller, ev->grant, ev->size);
		chardriver_reply_task(ev->caller, ev->req_id, r);
		ev->suspended = FALSE;
	} else if (ev->selector != NONE) {
		chardriver_reply_select(ev->selector, EVDEV0_MINOR + idx,
		    CDEV_OP_RD);
		ev->selector = NONE;
	}
}

/*
 * Convert an event of a driver for the device of slot id. Return TRUE if a
 * process holds EVIOCGRAB on the device: then the event goes nowhere else.
 */
int
evdev_event(int id, int page, int code, int value, int flags)
{
	struct evdev *ev;
	int idx, type, ecode, evalue;

	if ((idx = evdev_index(id)) < 0)
		return FALSE;
	ev = &evdevs[idx];

	type = -1;
	ecode = 0;
	evalue = value;
	switch (page) {
	case INPUT_PAGE_KEY:
		if (code < 256 && evdev_hid_keys[code] != KEY_RESERVED) {
			type = EV_KEY;
			ecode = evdev_hid_keys[code];
		}
		break;
	case INPUT_PAGE_BUTTON:
		if (code >= 1 && code <= EVDEV_NBUTTONS) {
			type = EV_KEY;
			ecode = evdev_buttons[code - 1];
		}
		break;
	case INPUT_PAGE_GD:
		if (code != INPUT_GD_X && code != INPUT_GD_Y)
			break;
		if (flags & INPUT_FLAG_REL) {
			type = EV_REL;
			ecode = code == INPUT_GD_X ? REL_X : REL_Y;
		} else {
			type = EV_ABS;
			ecode = code == INPUT_GD_X ? ABS_X : ABS_Y;
			ev->abs[ecode] = value;
		}
		break;
	}

	if (type == EV_KEY) {
		/* A press of a key that is down is a repeat. */
		if (value == INPUT_RELEASE) {
			evbit_clear(ev->keys, ecode);
			evalue = 0;
		} else {
			evalue = evbit_test(ev->keys, ecode) ? 2 : 1;
			evbit_set(ev->keys, ecode);
		}
	}

	if (!ev->opened)
		return FALSE;

	if (type >= 0)
		evdev_push(ev, type, ecode, evalue);
	if (!(flags & INPUT_FLAG_MORE) && ev->count > ev->ready)
		evdev_sync(ev, idx);

	return ev->grabbed;
}

/*
 * The driver of slot id is gone: release its keys, and wake up a reader.
 */
void
evdev_disconnect(int id)
{
	struct evdev *ev;
	int idx, k;

	if ((idx = evdev_index(id)) < 0)
		return;
	ev = &evdevs[idx];

	for (k = 0; k < KEY_CNT; k++) {
		if (evbit_test(ev->keys, k)) {
			evbit_clear(ev->keys, k);
			if (ev->opened)
				evdev_push(ev, EV_KEY, k, 0);
		}
	}
	if (ev->opened && ev->count > ev->ready)
		evdev_sync(ev, idx);
}
