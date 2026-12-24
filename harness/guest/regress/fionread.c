/*
 * fionread: FIONREAD gives the number of bytes that a read can return, on
 * a pseudo terminal (canonical and raw mode), a pipe, a regular file and a
 * UNIX socket.
 *
 * Root cause: <sys/ioctl.h> of MINIX defined FIONREAD again in
 * <sys/ioc_file.h> as _IOR('f', 1, int), after the NetBSD value
 * _IOR('f', 127, int) of <sys/filio.h>. Programs and drivers thus had
 * different values, and the tty and pty drivers and VFS (pipes and files)
 * did not have FIONREAD. The first check shows the value.
 */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <util.h>

static int fail;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf(" (errno %d)\n", errno);				\
		fail = 1;						\
	}								\
} while (0)

static int
nread(int fd)
{
	int n = -1;

	if (ioctl(fd, FIONREAD, &n) != 0)
		return -1;
	return n;
}

int
main(void)
{
	struct termios t;
	int m, s, p[2], sv[2], fd, n;
	char buf[16];

	alarm(30);
	CHECK(FIONREAD == _IOR('f', 127, int),
	    "FIONREAD is 0x%lx, not _IOR('f', 127, int)",
	    (unsigned long) FIONREAD);

	if (openpty(&m, &s, NULL, NULL, NULL) != 0) {
		printf("FAIL: openpty (errno %d)\n", errno);
		return 1;
	}
	write(m, "ab\ncd", 5);
	usleep(200000);
	CHECK((n = nread(s)) == 3, "pty, canonical mode: %d, not 3", n);
	tcgetattr(s, &t);
	cfmakeraw(&t);
	tcsetattr(s, TCSANOW, &t);
	usleep(100000);
	CHECK((n = nread(s)) == 5, "pty, raw mode: %d, not 5", n);
	close(s);
	close(m);

	pipe(p);
	write(p[1], "hello", 5);
	CHECK((n = nread(p[0])) == 5, "pipe: %d, not 5", n);
	read(p[0], buf, 2);
	CHECK((n = nread(p[0])) == 3, "pipe after a read: %d, not 3", n);

	fd = open("/tmp/fionread.tmp", O_RDWR | O_CREAT | O_TRUNC, 0600);
	write(fd, "0123456789", 10);
	lseek(fd, 4, SEEK_SET);
	CHECK((n = nread(fd)) == 6, "file: %d, not 6", n);
	close(fd);
	unlink("/tmp/fionread.tmp");

	socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
	write(sv[0], "xyz", 3);
	usleep(100000);
	CHECK((n = nread(sv[1])) == 3, "UNIX socket: %d, not 3", n);

	printf("fionread: %s\n", fail ? "FAIL" : "PASS");
	return fail;
}
