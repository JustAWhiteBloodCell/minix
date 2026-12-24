/*
 * USB HID reports: convert keyboard and pointer reports into input events.
 *
 * A keyboard uses the boot protocol: a report has a byte of modifier keys,
 * a reserved byte, and the usage codes of up to six keys that are down. The
 * driver sends a press event for each key that comes down and a release
 * event for each key that comes up. USB keyboards do not repeat keys, thus
 * the driver repeats the last key that came down.
 *
 * A pointer uses the report protocol. hid_ptr_parse() finds the X and Y
 * axes and the buttons in the report descriptor. A relative axis gives
 * relative motion events. An absolute axis (a tablet, a touch screen, the
 * pointer of a network KVM) gives absolute events, scaled from the logical
 * range of the axis to 0..INPUT_ABS_MAX.
 */

#include <minix/drivers.h>
#include <minix/inputdriver.h>

#include "hid.h"

/* Key repeat: delay and interval in milliseconds. */
#define HID_REPEAT_DELAY	500
#define HID_REPEAT_RATE		33

/* Report descriptor items (HID 1.11, section 6.2.2). */
#define ITEM_INPUT		0x80
#define ITEM_COLLECTION		0xa0
#define ITEM_END_COLLECTION	0xc0
#define ITEM_USAGE_PAGE		0x04
#define ITEM_LOGICAL_MIN	0x14
#define ITEM_LOGICAL_MAX	0x24
#define ITEM_REPORT_SIZE	0x74
#define ITEM_REPORT_ID		0x84
#define ITEM_REPORT_COUNT	0x94
#define ITEM_USAGE		0x08
#define ITEM_USAGE_MIN		0x18
#define ITEM_USAGE_MAX		0x28

#define INPUT_CONSTANT		0x01
#define INPUT_VARIABLE		0x02
#define INPUT_RELATIVE		0x04

#define MAX_USAGES		16
#define MAX_REPORT_IDS		16

static clock_t
ms_to_ticks(unsigned int ms)
{
	return (clock_t)((ms * sys_hz() + 999) / 1000);
}

static i32_t
item_signed(u32_t v, int size)
{
	switch (size) {
	case 1:	return (i8_t)v;
	case 2:	return (i16_t)v;
	default: return (i32_t)v;
	}
}

/*
 * Find the X axis, the Y axis and the buttons in a report descriptor.
 * Return OK if the device has an X and a Y axis.
 */
int
hid_ptr_parse(struct hid_ptr *p, const u8_t *desc, size_t len)
{
	u32_t page = 0, upage, rsize = 0, rcount = 0, usage_min = 0, usage_max = 0;
	u32_t usages[MAX_USAGES];
	i32_t lmin = 0, lmax = 0;
	unsigned int nusages = 0, id = 0, i;
	u16_t pos[MAX_REPORT_IDS];
	int have_x = FALSE, have_y = FALSE, have_range = FALSE;
	size_t off = 0;

	memset(p, 0, sizeof(*p));
	memset(pos, 0, sizeof(pos));

	while (off < len) {
		u8_t prefix = desc[off];
		int size = prefix & 3;
		u32_t v = 0;
		int k;

		if (size == 3)
			size = 4;
		if (prefix == 0xfe) {		/* long item: skip it */
			if (off + 1 >= len)
				break;
			off += 3 + desc[off + 1];
			continue;
		}
		if (off + 1 + size > len)
			break;
		for (k = 0; k < size; k++)
			v |= (u32_t)desc[off + 1 + k] << (8 * k);
		off += 1 + size;

		switch (prefix & 0xfc) {
		case ITEM_USAGE_PAGE:	page = v; break;
		case ITEM_LOGICAL_MIN:	lmin = item_signed(v, size); break;
		case ITEM_LOGICAL_MAX:
			/* A maximum that fits in its field is unsigned when
			 * the minimum is not negative. */
			lmax = lmin >= 0 ? (i32_t)v : item_signed(v, size);
			break;
		case ITEM_REPORT_SIZE:	rsize = v; break;
		case ITEM_REPORT_COUNT:	rcount = v; break;
		case ITEM_REPORT_ID:
			if (v == 0 || v >= MAX_REPORT_IDS)
				return EINVAL;
			id = v;
			p->has_ids = TRUE;
			break;
		case ITEM_USAGE:
			if (nusages < MAX_USAGES)
				usages[nusages++] = v;
			break;
		case ITEM_USAGE_MIN:	usage_min = v; have_range = TRUE; break;
		case ITEM_USAGE_MAX:	usage_max = v; have_range = TRUE; break;
		case ITEM_INPUT:
			for (i = 0; i < rcount; i++) {
				struct hid_field *f;
				u32_t u;

				if (v & INPUT_CONSTANT)
					u = 0;
				else if (nusages > 0)
					u = usages[i < nusages ? i : nusages - 1];
				else if (have_range &&
				    usage_min + i <= usage_max)
					u = usage_min + i;
				else
					u = 0;
				/* An extended usage has its own page. */
				upage = u > 0xffff ? u >> 16 : page;
				u &= 0xffff;
				if ((v & INPUT_VARIABLE) && u != 0 &&
				    p->nfields < HID_MAX_FIELDS &&
				    rsize > 0 && rsize <= 32 &&
				    ((upage == INPUT_PAGE_GD &&
				      (u == INPUT_GD_X || u == INPUT_GD_Y)) ||
				     (upage == INPUT_PAGE_BUTTON &&
				      u <= HID_MAX_BUTTONS))) {
					f = &p->field[p->nfields++];
					f->id = id;
					f->size = rsize;
					f->rel = !!(v & INPUT_RELATIVE);
					f->page = upage;
					f->usage = u;
					f->pos = pos[id];
					f->min = lmin;
					f->max = lmax;
					if (upage == INPUT_PAGE_GD)
						*(u == INPUT_GD_X ? &have_x :
						    &have_y) = TRUE;
				}
				pos[id] += rsize;
			}
			/* FALLTHROUGH */
		case ITEM_COLLECTION:
		case ITEM_END_COLLECTION:
		case 0x90:			/* output */
		case 0xb0:			/* feature */
			nusages = 0;
			have_range = FALSE;
			break;
		}
	}

	return have_x && have_y ? OK : ENODEV;
}

static i32_t
field_value(const struct hid_field *f, const u8_t *buf, size_t len)
{
	unsigned int bit, i;
	u32_t v = 0;

	for (i = 0; i < f->size; i++) {
		bit = f->pos + i;
		if (bit / 8 >= len)
			break;
		if (buf[bit / 8] & (1 << (bit % 8)))
			v |= 1U << i;
	}
	/* Sign-extend when the logical minimum is negative. */
	if (f->min < 0 && f->size < 32 && (v & (1U << (f->size - 1))))
		v |= ~0U << f->size;
	return (i32_t)v;
}

/*
 * Tell if a pointer gives absolute X and Y (a tablet).
 */
static int
hid_ptr_absolute(const struct hid_ptr *p)
{
	int n;

	for (n = 0; n < p->nfields; n++)
		if (p->field[n].page == INPUT_PAGE_GD && !p->field[n].rel)
			return TRUE;
	return FALSE;
}

void
hid_ptr_report(struct hid_ptr *p, const u8_t *buf, size_t len)
{
	struct { unsigned short page, code; int value, flags; }
	    ev[HID_MAX_BUTTONS + 2];
	unsigned int buttons, changed, id = 0;
	i32_t dx = 0, dy = 0, absx = 0, absy = 0;
	int i, n, kind, got_abs = FALSE, has_absx = FALSE, has_absy = FALSE;

	if (p->has_ids) {
		if (len < 1)
			return;
		id = buf[0];
		buf++;
		len--;
	}

	buttons = p->buttons;
	for (n = 0; n < p->nfields; n++) {
		const struct hid_field *f = &p->field[n];
		i32_t v, span;

		if (f->id != id)
			continue;
		v = field_value(f, buf, len);
		if (f->page == INPUT_PAGE_BUTTON) {
			if (v)
				buttons |= 1U << (f->usage - 1);
			else
				buttons &= ~(1U << (f->usage - 1));
			continue;
		}
		if (f->rel) {
			*(f->usage == INPUT_GD_X ? &dx : &dy) += v;
			continue;
		}
		/* Absolute: scale to 0..INPUT_ABS_MAX, and send a change. */
		span = f->max - f->min;
		if (span <= 0)
			continue;
		if (v < f->min)
			v = f->min;
		if (v > f->max)
			v = f->max;
		v = (i32_t)(((int64_t)(v - f->min) * INPUT_ABS_MAX) / span);
		if (f->usage == INPUT_GD_X) {
			absx = v;
			has_absx = !p->have_abs || v != p->last_x;
			p->last_x = v;
		} else {
			absy = v;
			has_absy = !p->have_abs || v != p->last_y;
			p->last_y = v;
		}
		got_abs = TRUE;
	}
	if (got_abs)
		p->have_abs = TRUE;

	changed = buttons ^ p->buttons;
	p->buttons = buttons;

	/*
	 * The events of one report go to the input server as one report. A
	 * device with absolute X and Y is a tablet, also for its buttons.
	 */
	n = 0;
	for (i = 0; i < HID_MAX_BUTTONS; i++) {
		if (changed & (1U << i)) {
			ev[n].page = INPUT_PAGE_BUTTON;
			ev[n].code = INPUT_BUTTON_1 + i;
			ev[n].value = (buttons & (1U << i)) ? INPUT_PRESS :
			    INPUT_RELEASE;
			ev[n++].flags = 0;
		}
	}
	if (dx != 0 || has_absx) {
		ev[n].page = INPUT_PAGE_GD;
		ev[n].code = INPUT_GD_X;
		ev[n].value = dx != 0 ? dx : absx;
		ev[n++].flags = dx != 0 ? INPUT_FLAG_REL : INPUT_FLAG_ABS;
	}
	if (dy != 0 || has_absy) {
		ev[n].page = INPUT_PAGE_GD;
		ev[n].code = INPUT_GD_Y;
		ev[n].value = dy != 0 ? dy : absy;
		ev[n++].flags = dy != 0 ? INPUT_FLAG_REL : INPUT_FLAG_ABS;
	}
	kind = hid_ptr_absolute(p) ? INPUTDRIVER_TABLET : INPUTDRIVER_MOUSE;
	for (i = 0; i < n; i++)
		inputdriver_send_event(kind, ev[i].page, ev[i].code,
		    ev[i].value,
		    ev[i].flags | (i < n - 1 ? INPUT_FLAG_MORE : 0));
}

static void
key_event(unsigned int code, int value)
{
	inputdriver_send_event(INPUTDRIVER_KBD, INPUT_PAGE_KEY, code, value, 0);
}

static int
has_key(const u8_t *keys, u8_t code)
{
	int i;

	for (i = 0; i < HID_KBD_KEYS; i++)
		if (keys[i] == code)
			return TRUE;
	return FALSE;
}

void
hid_kbd_report(struct hid_kbd *k, const u8_t *buf, size_t len, clock_t now)
{
	u8_t mods, changed;
	int i;

	if (len < 2 + HID_KBD_KEYS)
		return;
	/* Usage 1 in all key positions: too many keys are down. */
	if (buf[2] == 1)
		return;

	mods = buf[0];
	changed = mods ^ k->mods;
	for (i = 0; i < 8; i++)
		if (changed & (1 << i))
			key_event(INPUT_KEY_LEFT_CTRL + i,
			    (mods & (1 << i)) ? INPUT_PRESS : INPUT_RELEASE);
	k->mods = mods;

	for (i = 0; i < HID_KBD_KEYS; i++)
		if (k->keys[i] > 1 && !has_key(&buf[2], k->keys[i])) {
			key_event(k->keys[i], INPUT_RELEASE);
			if (k->repeat_key == k->keys[i])
				k->repeat_key = 0;
		}
	for (i = 0; i < HID_KBD_KEYS; i++)
		if (buf[2 + i] > 1 && !has_key(k->keys, buf[2 + i])) {
			key_event(buf[2 + i], INPUT_PRESS);
			k->repeat_key = buf[2 + i];
			k->repeat_at = now + ms_to_ticks(HID_REPEAT_DELAY);
		}
	memcpy(k->keys, &buf[2], HID_KBD_KEYS);
}

/*
 * Send a release event for each key that is down, for example when the
 * keyboard is disconnected.
 */
void
hid_kbd_release_all(struct hid_kbd *k)
{
	u8_t none[2 + HID_KBD_KEYS];

	memset(none, 0, sizeof(none));
	hid_kbd_report(k, none, sizeof(none), 0);
}

/*
 * Repeat the last key that came down, if it is time.
 */
void
hid_kbd_repeat(struct hid_kbd *k, clock_t now)
{
	if (k->repeat_key == 0 || now < k->repeat_at)
		return;
	key_event(k->repeat_key, INPUT_PRESS);
	/* The next repeat follows the schedule, not the time of this one,
	 * so that a late timer does not make the rate lower. */
	k->repeat_at += ms_to_ticks(HID_REPEAT_RATE);
	if (k->repeat_at <= now)
		k->repeat_at = now + 1;
}
