#ifndef _XHCI_HID_H
#define _XHCI_HID_H

/*
 * USB HID devices: keyboards in the boot protocol, and pointers (mice,
 * tablets, touch screens) in the report protocol with the fields from the
 * report descriptor.
 */

#define HID_KBD_KEYS		6	/* key codes in a boot report */
#define HID_MAX_FIELDS		32
#define HID_MAX_BUTTONS		8

/* One value in an input report. */
struct hid_field {
	u8_t id;		/* report ID, 0 if the device has no IDs */
	u8_t size;		/* bits */
	u8_t rel;		/* relative value */
	u16_t page;
	u16_t usage;
	u16_t pos;		/* bit position after the report ID */
	i32_t min, max;		/* logical minimum and maximum */
};

struct hid_kbd {
	u8_t mods;
	u8_t keys[HID_KBD_KEYS];
	u8_t repeat_key;	/* the key that repeats, 0 if none */
	clock_t repeat_at;	/* when it repeats next */
};

struct hid_ptr {
	int nfields;
	int has_ids;
	struct hid_field field[HID_MAX_FIELDS];
	unsigned int buttons;
	int have_abs;		/* last_x and last_y are valid */
	i32_t last_x, last_y;
};

int hid_ptr_parse(struct hid_ptr *p, const u8_t *desc, size_t len);
void hid_ptr_report(struct hid_ptr *p, const u8_t *buf, size_t len);
void hid_kbd_report(struct hid_kbd *k, const u8_t *buf, size_t len,
	clock_t now);
void hid_kbd_release_all(struct hid_kbd *k);
void hid_kbd_repeat(struct hid_kbd *k, clock_t now);

#endif /* !_XHCI_HID_H */
