/*
 * ptyrun COMMAND [ARG ...]: run a command in a new session, with a pseudo
 * terminal as its controlling terminal and as its standard input, output
 * and error. Copy the output of the terminal to standard output. Give the
 * exit status of the command.
 *
 * The harness runs commands without a terminal. Some tests need one: for
 * example, they call ttyname(0) or open /dev/tty.
 */
#include <sys/ioctl.h>
#include <sys/wait.h>

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>
#include <util.h>

int main(int argc, char *argv[])
{
	char name[64], buf[4096];
	struct termios t;
	int master, slave, fd, status;
	ssize_t n;
	pid_t pid;

	if (argc < 2)
		errx(2, "usage: ptyrun command [arg ...]");
	if (openpty(&master, &slave, name, NULL, NULL) < 0)
		err(2, "openpty");

	/* Give the output without changes: no CR before each LF. */
	if (tcgetattr(slave, &t) == 0) {
		t.c_oflag &= ~OPOST;
		tcsetattr(slave, TCSANOW, &t);
	}

	switch (pid = fork()) {
	case -1:
		err(2, "fork");
	case 0:
		close(master);
		if (setsid() < 0)
			err(2, "setsid");
		/* The first terminal that a session leader opens becomes
		 * its controlling terminal.
		 */
		if ((fd = open(name, O_RDWR)) < 0)
			err(2, "%s", name);
#ifdef TIOCSCTTY
		(void)ioctl(fd, TIOCSCTTY, 0);
#endif
		dup2(fd, 0);
		dup2(fd, 1);
		dup2(fd, 2);
		if (fd > 2)
			close(fd);
		close(slave);
		execvp(argv[1], argv + 1);
		err(127, "%s", argv[1]);
	}

	close(slave);
	for (;;) {
		n = read(master, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;		/* the last slave descriptor closed */
		fwrite(buf, 1, (size_t)n, stdout);
		fflush(stdout);
	}
	if (waitpid(pid, &status, 0) < 0)
		err(2, "waitpid");
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	return 128 + WTERMSIG(status);
}
