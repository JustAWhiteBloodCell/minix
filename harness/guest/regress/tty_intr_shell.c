/*
 * Ctrl+C stops the command that an interactive shell runs.
 *
 * Usage: tty_intr_shell SHELL [jobs]
 *
 * The test starts "SHELL -i" as a session leader on a pseudo-terminal. The
 * shell runs "sleep 30". Then the test writes Ctrl+C to the master side and
 * a command that prints a mark. The shell prints the mark only when SIGINT
 * stopped the sleep. A shell that puts a command in its own process group
 * must make that group the foreground group of the terminal; otherwise
 * Ctrl+C goes to the group of the shell, and the sleep continues.
 *
 * With "jobs", the test first writes Ctrl+Z: the shell must report the
 * stopped job ("Stopped" or "Suspended"). Then "fg" continues the job in
 * the foreground, and Ctrl+C stops it.
 */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <util.h>

/* The terminal echoes the input line: the command has quotes in the mark,
 * so that only the output of the shell has the mark. */
#define MARK "mark-after-intr"
#define MARK_COMMAND "echo mark-\"\"after-intr\n"

/* Read from the master side for 'seconds', or until 'want' is in the
 * output. Return 1 if 'want' was found. */
static int
expect(int master, const char *want, int seconds)
{
	static char buf[8192];
	static size_t len;
	time_t end = time(NULL) + seconds;
	struct pollfd pfd;
	ssize_t n;

	pfd.fd = master;
	pfd.events = POLLIN;
	while (time(NULL) < end) {
		if (want != NULL && memmem(buf, len, want, strlen(want)) != NULL) {
			len = 0;
			return 1;
		}
		if (poll(&pfd, 1, 200) <= 0)
			continue;
		if (len == sizeof(buf))
			len = 0;
		n = read(master, buf + len, sizeof(buf) - len);
		if (n <= 0)
			break;
		len += (size_t)n;
	}
	if (want == NULL) {
		len = 0;
		return 1;
	}
	return 0;
}

static void
say(int master, const char *s)
{
	write(master, s, strlen(s));
}

int
main(int argc, char *argv[])
{
	int master, slave, status, ok;
	pid_t pid;

	if (argc != 2 && (argc != 3 || strcmp(argv[2], "jobs") != 0)) {
		fprintf(stderr, "usage: tty_intr_shell SHELL [jobs]\n");
		return 2;
	}
	if (openpty(&master, &slave, NULL, NULL, NULL) == -1) {
		perror("openpty");
		return 1;
	}
	pid = fork();
	if (pid == -1) {
		perror("fork");
		return 1;
	}
	if (pid == 0) {
		close(master);
		setsid();
		if (ioctl(slave, TIOCSCTTY, 0) == -1)
			_exit(126);
		dup2(slave, 0);
		dup2(slave, 1);
		dup2(slave, 2);
		if (slave > 2)
			close(slave);
		setenv("PS1", "$ ", 1);
		execl(argv[1], argv[1], "-i", (char *)NULL);
		_exit(127);
	}
	close(slave);

	/* Let the shell start, then run the command. */
	expect(master, NULL, 2);
	say(master, "sleep 30\n");
	expect(master, NULL, 2);
	ok = 1;
	if (argc == 3) {
		/* ksh reports "Stopped", sh reports "Suspended". */
		say(master, "\032");
		ok = expect(master, "Stopped", 5) ||
		    expect(master, "Suspended", 1);
		say(master, "fg\n");
		expect(master, NULL, 2);
	}
	say(master, "\003");
	say(master, MARK_COMMAND);
	ok = expect(master, MARK "\r\n", 10) && ok;

	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);

	printf("%s  %s the command of an interactive %s\n",
	    ok ? "PASS" : "FAIL", argc == 3 ? "Ctrl+Z, fg and Ctrl+C stop" :
	    "Ctrl+C stops", argv[1]);
	return !ok;
}
