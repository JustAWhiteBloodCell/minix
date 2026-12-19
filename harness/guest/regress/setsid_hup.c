/*
 * When a session leader exits, its process group gets SIGHUP only if the
 * leader was the controlling process of a terminal.
 *
 * Root cause of the issue: PM sent SIGHUP to the process group of each
 * session leader that exited, also when the session had no controlling
 * terminal. A daemon that is started with setsid(), and that then calls
 * daemon(3), is a session leader without a terminal. Its exit after the
 * fork killed the child with SIGHUP. Under OpenRC, start-stop-daemon calls
 * setsid() before it starts syslogd and inetd, thus these daemons stopped
 * at once and rc-status showed them as "crashed".
 *
 * The check makes two sessions. Each session leader starts a child in its
 * process group and exits. The leader without a terminal must cause no
 * signal. The leader with a pseudo terminal as its controlling terminal
 * must cause SIGHUP.
 */
#include <sys/ioctl.h>
#include <sys/wait.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <util.h>

static volatile sig_atomic_t got_hup;

static void
on_hup(int sig)
{
	(void)sig;
	got_hup = 1;
}

/*
 * Make a new session, with the pseudo terminal 'slave' as the controlling
 * terminal if it is not -1. The session leader starts a child and exits.
 * The child writes 'H' to 'out' if it gets SIGHUP, or '-' after 2 seconds.
 */
static void
session(int slave, int out)
{
	struct sigaction sa;
	pid_t pid;
	char c;
	int i;

	if (setsid() == -1) {
		printf("FAIL: setsid: %s\n", strerror(errno));
		_exit(1);
	}
	if (slave != -1 && ioctl(slave, TIOCSCTTY, 0) == -1) {
		printf("FAIL: TIOCSCTTY: %s\n", strerror(errno));
		_exit(1);
	}

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_hup;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGHUP, &sa, NULL);

	pid = fork();
	if (pid == -1)
		_exit(1);
	if (pid > 0)
		_exit(0);	/* The session leader exits. */

	for (i = 0; i < 20 && !got_hup; i++)
		usleep(100000);
	c = got_hup ? 'H' : '-';
	(void)write(out, &c, 1);
	_exit(0);
}

static char
run(int slave)
{
	int fd[2], status;
	pid_t pid;
	char c;

	if (pipe(fd) == -1)
		return '?';
	pid = fork();
	if (pid == -1)
		return '?';
	if (pid == 0) {
		close(fd[0]);
		session(slave, fd[1]);
	}
	close(fd[1]);
	waitpid(pid, &status, 0);
	if (read(fd[0], &c, 1) != 1)
		c = '?';
	close(fd[0]);
	return c;
}

int
main(void)
{
	int master, slave, fail = 0;
	char c;

	alarm(30);

	c = run(-1);
	if (c != '-') {
		printf("FAIL: no terminal: the child of the session leader "
		    "got %s\n", c == 'H' ? "SIGHUP" : "no answer");
		fail = 1;
	} else
		printf("ok: no terminal: no SIGHUP\n");

	if (openpty(&master, &slave, NULL, NULL, NULL) == -1) {
		printf("FAIL: openpty: %s\n", strerror(errno));
		return 1;
	}
	c = run(slave);
	if (c != 'H') {
		printf("FAIL: controlling terminal: the child of the session "
		    "leader got %s\n", c == '-' ? "no SIGHUP" : "no answer");
		fail = 1;
	} else
		printf("ok: controlling terminal: SIGHUP\n");
	close(slave);
	close(master);

	return fail;
}
