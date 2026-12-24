/*
 * tty: terminals of a FreeBSD program (docs/freebsd-compat.md, group 2).
 * It checks openpty(3) (posix_openpt, grantpt, unlockpt and ptsname, with
 * TIOCPTMASTER and FIODGNAME); ttyname(3) of the slave; tcgetattr and
 * tcsetattr; the window size; FIONREAD; and an interactive FreeBSD sh on
 * the slave as its controlling terminal.
 *
 * Root cause that it shows if it fails: the ioctl translation of the shim
 * (sys_tty.c of minix/compat/fbsdshim).
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <libutil.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static int fail;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf(" (errno %d)\n", errno);				\
		fail = 1;						\
	}								\
} while (0)

/* Read from 'fd' until 'want' is in the output or 5 seconds pass. */
static int
read_until(int fd, char *buf, size_t len, const char *want)
{
	struct pollfd p = { fd, POLLIN, 0 };
	size_t used = 0;
	ssize_t n;

	buf[0] = '\0';
	while (used + 1 < len && strstr(buf, want) == NULL) {
		if (poll(&p, 1, 5000) != 1)
			return 0;
		if ((n = read(fd, buf + used, len - used - 1)) <= 0)
			return 0;
		used += n;
		buf[used] = '\0';
	}
	return strstr(buf, want) != NULL;
}

int
main(int argc, char **argv)
{
	char name[64], buf[4096], *tn;
	struct winsize ws = { 30, 100, 0, 0 }, ws2;
	struct termios t, t2;
	int master, slave, n, status;
	pid_t pid;

	(void) argc;
	alarm(60);
	if (openpty(&master, &slave, name, NULL, NULL) != 0) {
		printf("FAIL: openpty (errno %d)\n", errno);
		return 1;
	}
	CHECK(strncmp(name, "/dev/pts/", 9) == 0, "openpty name %s", name);
	CHECK(isatty(slave) && isatty(master), "isatty");
	tn = ttyname(slave);
	CHECK(tn != NULL && strcmp(tn, name) == 0, "ttyname %s, not %s",
	    tn ? tn : "NULL", name);

	CHECK(tcgetattr(slave, &t) == 0, "tcgetattr");
	CHECK((t.c_lflag & ICANON) && (t.c_lflag & ECHO), "default lflag 0x%x",
	    (unsigned) t.c_lflag);
	t2 = t;
	cfmakeraw(&t2);
	t2.c_cflag |= CRTSCTS;
	CHECK(tcsetattr(slave, TCSANOW, &t2) == 0, "tcsetattr raw");
	memset(&t2, 0, sizeof(t2));
	CHECK(tcgetattr(slave, &t2) == 0 && !(t2.c_lflag & ICANON) &&
	    (t2.c_cflag & CRTSCTS) == CRTSCTS, "raw mode 0x%x 0x%x",
	    (unsigned) t2.c_lflag, (unsigned) t2.c_cflag);

	CHECK(ioctl(master, TIOCSWINSZ, &ws) == 0, "TIOCSWINSZ");
	CHECK(ioctl(slave, TIOCGWINSZ, &ws2) == 0 && ws2.ws_row == 30 &&
	    ws2.ws_col == 100, "TIOCGWINSZ %d %d", ws2.ws_row, ws2.ws_col);

	CHECK(write(master, "abc", 3) == 3, "write master");
	usleep(100000);
	n = -1;
	CHECK(ioctl(slave, FIONREAD, &n) == 0 && n == 3, "FIONREAD %d", n);
	CHECK(read(slave, buf, 3) == 3 && memcmp(buf, "abc", 3) == 0,
	    "read slave");
	CHECK(tcsetattr(slave, TCSANOW, &t) == 0, "tcsetattr back");

	/* An interactive FreeBSD sh on the slave. */
	if ((pid = fork()) == 0) {
		close(master);
		setsid();
		ioctl(slave, TIOCSCTTY, 0);
		dup2(slave, 0);
		dup2(slave, 1);
		dup2(slave, 2);
		if (slave > 2)
			close(slave);
		execl("/compat/freebsd/bin/sh", "sh", "-i", (char *) NULL);
		_exit(127);
	}
	close(slave);
	write(master, "echo hi$((1+2)); tty\n", 21);
	CHECK(read_until(master, buf, sizeof(buf), "hi3"), "sh output: %s", buf);
	CHECK(strstr(buf, "/dev/pts/") != NULL || read_until(master, buf,
	    sizeof(buf), "/dev/pts/"), "tty in sh: %s", buf);
	write(master, "exit\n", 5);
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0, "sh status 0x%x", status);

	printf("%s: %s\n", argv[0], fail ? "FAIL" : "PASS");
	return fail;
}
