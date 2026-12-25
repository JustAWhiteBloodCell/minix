/*
 * evdev: the evdev devices of the input server (/dev/input/eventN).
 *
 * The current X input driver (xf86-input-evdev), libevdev and libinput read
 * evdev devices; the input drivers of the old X server used MINIX code that
 * the upstream drivers do not have. The input server gives an evdev device
 * for each keyboard, mouse and tablet slot (minix/servers/input/evdev.c).
 *
 * The checks, on the PS/2 keyboard and mouse of QEMU (pckbd; event0 is the
 * first keyboard, event4 the first mouse):
 * - EVIOCGVERSION, EVIOCGID and EVIOCGNAME answer.
 * - EVIOCGBIT: the keyboard has EV_KEY with KEY_A and KEY_LEFTSHIFT, EV_LED
 *   and EV_REP, and no EV_REL; the mouse has EV_REL with REL_X and REL_Y and
 *   EV_KEY with BTN_LEFT, and no EV_ABS (xf86-input-evdev ignores the
 *   absolute axes of a device that also has relative axes).
 * - A bit ioctl with a short length gives only that length.
 * - EVIOCGKEY gives no key down; EVIOCGABS gives EINVAL on a mouse.
 * - A second open gives EBUSY; EVIOCGRAB twice gives EBUSY, a release
 *   without a grab EINVAL. The argument of EVIOCGRAB is an int value, not
 *   a pointer (_IOWINT): libc gives the driver the value.
 * - A nonblocking read with no events gives EAGAIN; a read smaller than one
 *   event gives EINVAL.
 * - EVIOCSCLOCKID takes CLOCK_MONOTONIC and refuses other clocks.
 * - A write of EV_LED events is accepted.
 * - The evdev device of a slot without a driver does not open (ENXIO), as
 *   the other device of the slot (/dev/kbdN, /dev/psmN). Root cause: the
 *   devfs nodes of all slots are always there, and evdev_open() accepted
 *   each slot. libudev then gave 10 keyboards and mice that are not there
 *   to the X server, and EVIOCGNAME gave "MINIX-CS  keyboard" (no driver).
 */
#include <sys/ioctl.h>
#include <sys/time.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <linux/input.h>

static int failures;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: ");					\
		printf(__VA_ARGS__);					\
		printf("\n");						\
		failures++;						\
	}								\
} while (0)

#define test_bit(map, bit) (((map)[(bit) / 8] >> ((bit) % 8)) & 1)

static void
check_keyboard(void)
{
	unsigned char types[EV_CNT / 8 + 1], keys[KEY_CNT / 8], rel[REL_CNT / 8 + 1];
	struct input_event ev;
	struct input_id id;
	char name[256];
	int fd, fd2, version, val;

	if ((fd = open("/dev/input/event0", O_RDWR | O_NONBLOCK)) < 0) {
		printf("FAIL: open /dev/input/event0: %s\n", strerror(errno));
		failures++;
		return;
	}

	CHECK(ioctl(fd, EVIOCGVERSION, &version) == 0 &&
	    version == EV_VERSION, "EVIOCGVERSION: %d", version);
	CHECK(ioctl(fd, EVIOCGID, &id) == 0 && id.bustype == BUS_I8042,
	    "EVIOCGID: bus type %d", id.bustype);
	memset(name, 0, sizeof(name));
	CHECK(ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 &&
	    strstr(name, "keyboard") != NULL, "EVIOCGNAME: \"%s\"", name);

	memset(types, 0, sizeof(types));
	CHECK(ioctl(fd, EVIOCGBIT(0, sizeof(types)), types) >= 0,
	    "EVIOCGBIT(0): %s", strerror(errno));
	CHECK(test_bit(types, EV_KEY) && test_bit(types, EV_LED) &&
	    test_bit(types, EV_REP) && !test_bit(types, EV_REL) &&
	    !test_bit(types, EV_ABS), "keyboard event types 0x%02x", types[0]);

	memset(keys, 0, sizeof(keys));
	CHECK(ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) >= 0 &&
	    test_bit(keys, KEY_A) && test_bit(keys, KEY_LEFTSHIFT) &&
	    test_bit(keys, KEY_ENTER) && !test_bit(keys, BTN_LEFT),
	    "keyboard keys: KEY_A %d KEY_LEFTSHIFT %d KEY_ENTER %d BTN_LEFT %d",
	    test_bit(keys, KEY_A), test_bit(keys, KEY_LEFTSHIFT),
	    test_bit(keys, KEY_ENTER), test_bit(keys, BTN_LEFT));

	memset(rel, 0, sizeof(rel));
	CHECK(ioctl(fd, EVIOCGBIT(EV_REL, sizeof(rel)), rel) >= 0 &&
	    rel[0] == 0, "keyboard relative axes 0x%02x", rel[0]);

	/* KEY_A is bit 30: a length of 2 bytes must not touch byte 2. */
	{
		unsigned char guard[4];

		memset(guard, 0xee, sizeof(guard));
		CHECK(ioctl(fd, EVIOCGBIT(EV_KEY, 2), guard) >= 0 &&
		    guard[2] == 0xee && guard[3] == 0xee,
		    "EVIOCGBIT with length 2 wrote past 2 bytes");
	}

	memset(keys, 0xff, sizeof(keys));
	CHECK(ioctl(fd, EVIOCGKEY(sizeof(keys)), keys) >= 0 &&
	    !test_bit(keys, KEY_A) && keys[0] == 0,
	    "EVIOCGKEY: keys down with no key pressed");

	CHECK((fd2 = open("/dev/input/event0", O_RDONLY)) < 0 &&
	    errno == EBUSY, "second open: %d (%s)", fd2, strerror(errno));
	if (fd2 >= 0)
		close(fd2);

	/* The argument of EVIOCGRAB is the value, as libevdev gives it. */
	CHECK(ioctl(fd, EVIOCGRAB, (void *)1) == 0, "EVIOCGRAB: %s",
	    strerror(errno));
	CHECK(ioctl(fd, EVIOCGRAB, (void *)1) < 0 && errno == EBUSY,
	    "second EVIOCGRAB: %s", strerror(errno));
	CHECK(ioctl(fd, EVIOCGRAB, (void *)0) == 0, "EVIOCGRAB release: %s",
	    strerror(errno));
	CHECK(ioctl(fd, EVIOCGRAB, (void *)0) < 0 && errno == EINVAL,
	    "EVIOCGRAB release without grab: %s", strerror(errno));

	CHECK(read(fd, &ev, sizeof(ev)) < 0 && errno == EAGAIN,
	    "nonblocking read with no events: %s", strerror(errno));
	CHECK(read(fd, &ev, sizeof(ev) - 1) < 0 && errno == EINVAL,
	    "read smaller than an event: %s", strerror(errno));

	val = CLOCK_MONOTONIC;
	CHECK(ioctl(fd, EVIOCSCLOCKID, &val) == 0, "EVIOCSCLOCKID: %s",
	    strerror(errno));
	val = 12345;
	CHECK(ioctl(fd, EVIOCSCLOCKID, &val) < 0 && errno == EINVAL,
	    "EVIOCSCLOCKID with a bad clock: %s", strerror(errno));

	memset(&ev, 0, sizeof(ev));
	ev.type = EV_LED;
	ev.code = LED_NUML;
	ev.value = 0;
	CHECK(write(fd, &ev, sizeof(ev)) == sizeof(ev), "write EV_LED: %s",
	    strerror(errno));

	close(fd);
}

static void
check_mouse(void)
{
	unsigned char types[EV_CNT / 8 + 1], keys[KEY_CNT / 8], rel[REL_CNT / 8 + 1];
	struct input_absinfo abs;
	int fd;

	if ((fd = open("/dev/input/event4", O_RDONLY | O_NONBLOCK)) < 0) {
		printf("FAIL: open /dev/input/event4: %s\n", strerror(errno));
		failures++;
		return;
	}

	memset(types, 0, sizeof(types));
	CHECK(ioctl(fd, EVIOCGBIT(0, sizeof(types)), types) >= 0 &&
	    test_bit(types, EV_KEY) && test_bit(types, EV_REL) &&
	    !test_bit(types, EV_ABS) && !test_bit(types, EV_LED),
	    "mouse event types 0x%02x", types[0]);
	memset(rel, 0, sizeof(rel));
	CHECK(ioctl(fd, EVIOCGBIT(EV_REL, sizeof(rel)), rel) >= 0 &&
	    test_bit(rel, REL_X) && test_bit(rel, REL_Y),
	    "mouse relative axes 0x%02x", rel[0]);
	memset(keys, 0, sizeof(keys));
	CHECK(ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) >= 0 &&
	    test_bit(keys, BTN_LEFT) && test_bit(keys, BTN_RIGHT) &&
	    !test_bit(keys, KEY_A), "mouse buttons");
	CHECK(ioctl(fd, EVIOCGABS(ABS_X), &abs) < 0 && errno == EINVAL,
	    "EVIOCGABS on a mouse: %s", strerror(errno));

	close(fd);
}

/*
 * Compare the open of each evdev device with the open of the other device
 * of its slot: the second to fourth keyboard (event1 to event3, kbd1 to
 * kbd3) and the second to fourth mouse (event5 to event7, psm1 to psm3).
 */
static void
check_empty_slots(void)
{
	static const struct {
		const char *evdev, *other;
	} slots[] = {
		{ "/dev/input/event1", "/dev/kbd1" },
		{ "/dev/input/event2", "/dev/kbd2" },
		{ "/dev/input/event3", "/dev/kbd3" },
		{ "/dev/input/event5", "/dev/psm1" },
		{ "/dev/input/event6", "/dev/psm2" },
		{ "/dev/input/event7", "/dev/psm3" },
	};
	unsigned int i, empty = 0;
	int fd, other_errno, evdev_errno;

	for (i = 0; i < sizeof(slots) / sizeof(slots[0]); i++) {
		errno = 0;
		if ((fd = open(slots[i].other, O_RDONLY | O_NONBLOCK)) >= 0)
			close(fd);
		other_errno = fd < 0 ? errno : 0;
		errno = 0;
		if ((fd = open(slots[i].evdev, O_RDONLY | O_NONBLOCK)) >= 0)
			close(fd);
		evdev_errno = fd < 0 ? errno : 0;
		if (other_errno == ENXIO) {
			empty++;
			CHECK(evdev_errno == ENXIO, "%s (no driver, %s gives "
			    "ENXIO): open gives %s", slots[i].evdev,
			    slots[i].other, evdev_errno == 0 ? "success" :
			    strerror(evdev_errno));
		} else
			CHECK(evdev_errno != ENXIO, "%s: ENXIO, but %s opens "
			    "(%s)", slots[i].evdev, slots[i].other,
			    other_errno == 0 ? "success" : strerror(other_errno));
	}
	CHECK(empty > 0, "each slot has a driver: no empty slot to check");
}

int
main(void)
{
	alarm(30);
	check_keyboard();
	check_mouse();
	check_empty_slots();
	if (failures == 0)
		printf("evdev: all checks pass\n");
	return failures != 0;
}
