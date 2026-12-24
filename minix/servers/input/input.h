#ifndef _SERVERS_INPUT_H
#define _SERVERS_INPUT_H

#include <minix/input.h>

/* Configuration. */
#define EVENTBUF_SIZE		32

#define KBDMUX_MINOR		0
#define KBD0_MINOR		1
#define KBD_MINORS		4

#define MOUSEMUX_MINOR		64
#define MOUSE0_MINOR		65
#define MOUSE_MINORS		4

#define TABLET0_MINOR		96
#define TABLET_MINORS		4

/* The evdev devices: one for each keyboard, mouse and tablet slot. */
#define EVDEV0_MINOR		128
#define EVDEV_MINORS		(KBD_MINORS + MOUSE_MINORS + TABLET_MINORS)

/* Constants. */
#define KBDMUX_DEV		0
#define FIRST_KBD_DEV		1
#define LAST_KBD_DEV		(FIRST_KBD_DEV + KBD_MINORS - 1)

#define MOUSEMUX_DEV		(LAST_KBD_DEV + 1)
#define FIRST_MOUSE_DEV		(MOUSEMUX_DEV + 1)
#define LAST_MOUSE_DEV		(FIRST_MOUSE_DEV + MOUSE_MINORS - 1)

#define FIRST_TABLET_DEV	(LAST_MOUSE_DEV + 1)
#define LAST_TABLET_DEV		(FIRST_TABLET_DEV + TABLET_MINORS - 1)

#define INPUT_DEV_MAX		(1 + KBD_MINORS + 1 + MOUSE_MINORS + \
				 TABLET_MINORS)

/* Input device state structure. */
struct input_dev {
	devminor_t minor;		/* minor number of this device */
	endpoint_t owner;		/* owning driver endpoint, or NONE */
	char label[DS_MAX_KEYLEN];	/* label of owning driver */
	struct input_event eventbuf[EVENTBUF_SIZE];	/* event ring buffer */
	unsigned int tail;		/* tail into ring buffer */
	unsigned int count;		/* number of elements in ring buffer */
	int opened;			/* has a process opened the device? */
	int suspended;			/* is a process suspended on a read? */
	endpoint_t caller;		/* endpoint for suspended read */
	cp_grant_id_t grant;		/* grant for suspended read */
	cdev_id_t req_id;		/* request ID for suspended read */
	endpoint_t selector;		/* read-selecting endpoint, or NONE */
	unsigned int leds;		/* LED mask - saved across connects */
};

/* evdev.c */
int evdev_minor(devminor_t minor);
void evdev_init(void);
int evdev_open(devminor_t minor);
int evdev_close(devminor_t minor);
ssize_t evdev_read(devminor_t minor, endpoint_t endpt, cp_grant_id_t grant,
	size_t size, int flags, cdev_id_t id);
ssize_t evdev_write(devminor_t minor, endpoint_t endpt, cp_grant_id_t grant,
	size_t size);
int evdev_ioctl(devminor_t minor, unsigned long request, endpoint_t endpt,
	cp_grant_id_t grant);
int evdev_cancel(devminor_t minor, endpoint_t endpt, cdev_id_t id);
int evdev_select(devminor_t minor, unsigned int ops, endpoint_t endpt);
int evdev_event(int id, int page, int code, int value, int flags);
void evdev_disconnect(int id);

/* input.c */
extern struct input_dev devs[INPUT_DEV_MAX];
void input_set_leds(devminor_t minor, unsigned int mask);

#endif /* !_SERVERS_INPUT_H */
