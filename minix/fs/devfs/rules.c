/*
 * The nodes of the drivers that have a fixed set of devices, with their
 * FreeBSD names (NetBSD names for the NetBSD audio layer). devfs adds the
 * nodes of a major when a driver serves the major, and removes them when
 * the driver stops.
 */
#include "devfs.h"

#define ROOT	0
#define DAEMON	1
#define WHEEL	0
#define KMEM	2
#define TTY	4

#define C(major, minor, perm, uid, gid, name) \
	{ major, minor, S_IFCHR | (perm), uid, gid, FALSE, name, NULL }
#define B(major, minor, perm, uid, gid, name) \
	{ major, minor, S_IFBLK | (perm), uid, gid, FALSE, name, NULL }
#define L(major, name, target) \
	{ major, 0, S_IFLNK | 0755, ROOT, WHEEL, FALSE, name, target }
/* A node of a major that VFS serves. */
#define V(major, minor, perm, name) \
	{ major, minor, S_IFCHR | (perm), ROOT, WHEEL, TRUE, name, NULL }
#define VL(name, target) \
	{ 0, 0, S_IFLNK | 0755, ROOT, WHEEL, TRUE, name, target }

const struct rule rules[] = {
	/* memory */
	B(MEMORY_MAJOR, 0, 0600, ROOT, KMEM, "md0"),
	C(MEMORY_MAJOR, 1, 0640, ROOT, KMEM, "mem"),
	C(MEMORY_MAJOR, 2, 0640, ROOT, KMEM, "kmem"),
	C(MEMORY_MAJOR, 3, 0666, ROOT, WHEEL, "null"),
	C(MEMORY_MAJOR, 5, 0666, ROOT, WHEEL, "zero"),
	B(MEMORY_MAJOR, 6, 0600, ROOT, KMEM, "imgrd"),

	/* tty: the virtual terminals and the serial ports */
	C(TTY_MAJOR, 0, 0600, ROOT, TTY, "console"),
	C(TTY_MAJOR, 0, 0620, ROOT, TTY, "ttyv0"),
	C(TTY_MAJOR, 1, 0620, ROOT, TTY, "ttyv1"),
	C(TTY_MAJOR, 2, 0620, ROOT, TTY, "ttyv2"),
	C(TTY_MAJOR, 3, 0620, ROOT, TTY, "ttyv3"),
	C(TTY_MAJOR, 15, 0222, ROOT, WHEEL, "log"),
	C(TTY_MAJOR, 16, 0660, ROOT, TTY, "ttyu0"),
	C(TTY_MAJOR, 17, 0660, ROOT, TTY, "ttyu1"),
	C(TTY_MAJOR, 18, 0660, ROOT, TTY, "ttyu2"),
	C(TTY_MAJOR, 19, 0660, ROOT, TTY, "ttyu3"),
	C(TTY_MAJOR, 125, 0600, ROOT, WHEEL, "video"),

	/* VFS: the controlling terminal and the file descriptors */
	V(CTTY_MAJOR, 0, 0666, "tty"),
	V(FDESC_MAJOR, 0, 0666, "fd/0"),
	V(FDESC_MAJOR, 1, 0666, "fd/1"),
	V(FDESC_MAJOR, 2, 0666, "fd/2"),
	VL("stdin", "fd/0"),
	VL("stdout", "fd/1"),
	VL("stderr", "fd/2"),

	C(PRINTER_MAJOR, 0, 0200, DAEMON, DAEMON, "lpt0"),
	C(TCPIP_MAJOR, 0, 0600, ROOT, WHEEL, "bpf"),
	L(TCPIP_MAJOR, "bpf0", "bpf"),
	C(PTY_MAJOR, 0, 0666, ROOT, TTY, "ptmx"),
	C(AUDIO_MAJOR, 0, 0666, ROOT, WHEEL, "audio"),
	C(AUDIO_MAJOR, 1, 0666, ROOT, WHEEL, "mixer"),
	C(LOG_MAJOR, 0, 0600, ROOT, WHEEL, "klog"),
	C(RANDOM_MAJOR, 0, 0644, ROOT, WHEEL, "random"),
	L(RANDOM_MAJOR, "urandom", "random"),
	C(HELLO_MAJOR, 0, 0644, ROOT, WHEEL, "hello"),
	C(FB_MAJOR, 0, 0644, ROOT, WHEEL, "fb0"),

	/* input: the multiplexers and the devices */
	C(INPUT_MAJOR, 0, 0600, ROOT, WHEEL, "kbdmux0"),
	C(INPUT_MAJOR, 64, 0600, ROOT, WHEEL, "sysmouse"),
	C(INPUT_MAJOR, 1, 0600, ROOT, WHEEL, "kbd0"),
	C(INPUT_MAJOR, 2, 0600, ROOT, WHEEL, "kbd1"),
	C(INPUT_MAJOR, 3, 0600, ROOT, WHEEL, "kbd2"),
	C(INPUT_MAJOR, 4, 0600, ROOT, WHEEL, "kbd3"),
	C(INPUT_MAJOR, 65, 0600, ROOT, WHEEL, "psm0"),
	C(INPUT_MAJOR, 66, 0600, ROOT, WHEEL, "psm1"),
	C(INPUT_MAJOR, 67, 0600, ROOT, WHEEL, "psm2"),
	C(INPUT_MAJOR, 68, 0600, ROOT, WHEEL, "psm3"),
	/* input: the evdev devices of the keyboards, mice and tablets */
	C(INPUT_MAJOR, 128, 0600, ROOT, WHEEL, "input/event0"),
	C(INPUT_MAJOR, 129, 0600, ROOT, WHEEL, "input/event1"),
	C(INPUT_MAJOR, 130, 0600, ROOT, WHEEL, "input/event2"),
	C(INPUT_MAJOR, 131, 0600, ROOT, WHEEL, "input/event3"),
	C(INPUT_MAJOR, 132, 0600, ROOT, WHEEL, "input/event4"),
	C(INPUT_MAJOR, 133, 0600, ROOT, WHEEL, "input/event5"),
	C(INPUT_MAJOR, 134, 0600, ROOT, WHEEL, "input/event6"),
	C(INPUT_MAJOR, 135, 0600, ROOT, WHEEL, "input/event7"),
	C(INPUT_MAJOR, 136, 0600, ROOT, WHEEL, "input/event8"),
	C(INPUT_MAJOR, 137, 0600, ROOT, WHEEL, "input/event9"),
	C(INPUT_MAJOR, 138, 0600, ROOT, WHEEL, "input/event10"),
	C(INPUT_MAJOR, 139, 0600, ROOT, WHEEL, "input/event11"),

	C(PCI_MAJOR, 0, 0600, ROOT, WHEEL, "pci"),
	C(ACPI_MAJOR, 0, 0644, ROOT, WHEEL, "acpi"),
	C(MQUEUE_MAJOR, 0, 0666, ROOT, WHEEL, "mqueue"),
	C(EVENTFD_MAJOR, 0, 0666, ROOT, WHEEL, "eventfd"),
	C(DTRACE_MAJOR, 0, 0600, ROOT, WHEEL, "dtrace/dtrace"),
	C(DEVCTL_MAJOR, 0, 0600, ROOT, WHEEL, "devctl"),

	/* NetBSD audio(4) */
	C(NBAUDIO_MAJOR, 0, 0666, ROOT, WHEEL, "sound0"),
	C(NBAUDIO_MAJOR, 16, 0666, ROOT, WHEEL, "mixer0"),
	C(NBAUDIO_MAJOR, 128, 0666, ROOT, WHEEL, "audio0"),
	C(NBAUDIO_MAJOR, 192, 0666, ROOT, WHEEL, "audioctl0"),

	/* vnd: the driver starts when vndconfig(8) configures a device */
	B(VND_BASE_MAJOR + 0, 0, 0640, ROOT, WHEEL, "vnd0"),
	B(VND_BASE_MAJOR + 1, 0, 0640, ROOT, WHEEL, "vnd1"),
	B(VND_BASE_MAJOR + 2, 0, 0640, ROOT, WHEEL, "vnd2"),
	B(VND_BASE_MAJOR + 3, 0, 0640, ROOT, WHEEL, "vnd3"),
	B(VND_BASE_MAJOR + 4, 0, 0640, ROOT, WHEEL, "vnd4"),
	B(VND_BASE_MAJOR + 5, 0, 0640, ROOT, WHEEL, "vnd5"),
	B(VND_BASE_MAJOR + 6, 0, 0640, ROOT, WHEEL, "vnd6"),
	B(VND_BASE_MAJOR + 7, 0, 0640, ROOT, WHEEL, "vnd7"),

};

const size_t nr_rules = sizeof(rules) / sizeof(rules[0]);

/*
 * The disk drivers. devfs asks the driver which drives and partitions
 * exist (disk.c). The label of a driver is "PREFIX_N".
 */
const struct disk_kind disk_kinds[] = {
	{ "virtio_blk",	"vtbd",	1 },
	{ "ahci",	"ada",	8 },
	{ "at_wini",	"ada",	4 },	/* two channels, two drives each */
	{ "nvme",	"nda",	1 },
	{ "mmc",	"mmcsd", 1 },
	{ "vnd",	"vnd",	1 },
	{ "usb_disk",	"da",	1 },	/* usb_storage, started by devmand */
};

const size_t nr_disk_kinds = sizeof(disk_kinds) / sizeof(disk_kinds[0]);
