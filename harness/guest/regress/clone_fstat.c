/*
 * fstat(2) of a cloned character device gives the device node that the
 * process opened: its device number (st_rdev), mode, owner and group.
 *
 * A driver can give each open of a device its own minor number
 * (CDEV_CLONED, for example /dev/ptmx or /dev/dri/card0). VFS then makes
 * a node on PFS for the new minor. That node had the device number of the
 * clone and the mode 0777, thus fstat(2) gave a device that has no node
 * in /dev. On Linux and FreeBSD, fstat(2) gives the node that was opened.
 * Programs use this to find the node of a descriptor: the intel X driver
 * (find_master_node()) and drmGetDeviceNameFromFd() of libdrm found no
 * node for /dev/dri/card0, and Xorg stopped with "No devices detected" on
 * a NUC with i915.
 *
 * The check opens /dev/ptmx (pty clones it) and compares fstat(2) of the
 * descriptor with stat(2) of /dev/ptmx. The clone must still work: the
 * slave of the master gets the data that the master writes.
 */
#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#define DEVICE	"/dev/ptmx"

static int failures;

#define FAIL(...) do {							\
	printf("FAIL: " __VA_ARGS__);					\
	failures++;							\
} while (0)

int
main(void)
{
	struct stat node, desc;
	struct termios t;
	char buf[8];
	const char *slave;
	int mfd, sfd;
	ssize_t n;

	alarm(30);
	if (stat(DEVICE, &node) != 0) {
		printf("FAIL: stat %s: %s\n", DEVICE, strerror(errno));
		return 1;
	}
	if ((mfd = posix_openpt(O_RDWR | O_NOCTTY)) < 0) {
		printf("FAIL: posix_openpt: %s\n", strerror(errno));
		return 1;
	}
	if (fstat(mfd, &desc) != 0) {
		printf("FAIL: fstat: %s\n", strerror(errno));
		return 1;
	}
	if (desc.st_rdev != node.st_rdev)
		FAIL("fstat gives the device 0x%jx, %s has 0x%jx\n",
		    (uintmax_t)desc.st_rdev, DEVICE, (uintmax_t)node.st_rdev);
	if (desc.st_mode != node.st_mode)
		FAIL("fstat gives the mode 0%o, %s has 0%o\n",
		    (unsigned int)desc.st_mode, DEVICE,
		    (unsigned int)node.st_mode);
	if (desc.st_uid != node.st_uid || desc.st_gid != node.st_gid)
		FAIL("fstat gives the owner %u:%u, %s has %u:%u\n",
		    (unsigned int)desc.st_uid, (unsigned int)desc.st_gid,
		    DEVICE, (unsigned int)node.st_uid,
		    (unsigned int)node.st_gid);

	/* The clone works: data from the master goes to the slave. */
	if (grantpt(mfd) != 0 || unlockpt(mfd) != 0 ||
	    (slave = ptsname(mfd)) == NULL) {
		printf("FAIL: grantpt, unlockpt or ptsname: %s\n",
		    strerror(errno));
		return 1;
	}
	if ((sfd = open(slave, O_RDWR | O_NOCTTY)) < 0) {
		printf("FAIL: open %s: %s\n", slave, strerror(errno));
		return 1;
	}
	if (tcgetattr(sfd, &t) == 0) {
		cfmakeraw(&t);
		tcsetattr(sfd, TCSANOW, &t);
	}
	if (write(mfd, "ping", 4) != 4)
		FAIL("write to the master: %s\n", strerror(errno));
	n = read(sfd, buf, sizeof(buf));
	if (n != 4 || memcmp(buf, "ping", 4) != 0)
		FAIL("the slave read %zd bytes, not \"ping\"\n", n);
	close(sfd);
	close(mfd);
	return failures != 0;
}
