/*
 * Job control on a terminal: a process that is not in the foreground
 * process group of its controlling terminal gets SIGTTIN when it reads the
 * terminal, and SIGTTOU when it changes the terminal settings or writes the
 * terminal with TOSTOP set.
 *
 * The default action of these signals stops the process group. The stopped
 * read waits, and the terminal stays usable for the foreground group. When
 * the group becomes the foreground group and SIGCONT continues it, the read
 * gets the input. A process that ignores SIGTTIN gets EIO; a process that
 * catches it gets EINTR. A job that SIGCONT continues in the background
 * (bg) stops again. Without TOSTOP, a process in the background can
 * write. A process that ignores SIGTTOU can change the settings.
 *
 * Without job control in the terminal driver, a read in the background
 * takes the input of the foreground group, or fails with EIO while the
 * shell reads.
 *
 * The test makes a session on a pseudo-terminal. The session leader is the
 * foreground group; it starts each job in a new process group.
 */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <util.h>

static int failures;
static int master, slave;
static volatile sig_atomic_t got_ttin;

static void
check(int ok, const char *title)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	if (!ok)
		failures++;
}

static void
on_ttin(int sig)
{
	(void)sig;
	got_ttin = 1;
}

static void
nap(int ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

	nanosleep(&ts, NULL);
}

/* Wait up to three seconds for a report of the child. Give 0 if none. */
static pid_t
wait_report(pid_t pid, int *status, int options)
{
	pid_t r;
	int i;

	for (i = 0; i < 300; i++) {
		r = waitpid(pid, status, options | WNOHANG);
		if (r != 0)
			return r;
		nap(10);
	}
	return 0;
}

/* Start a job in a new process group in the background. */
static pid_t
job(void (*body)(void))
{
	pid_t pid = fork();

	if (pid == 0) {
		setpgid(0, 0);
		body();
		_exit(99);
	}
	setpgid(pid, pid);
	return pid;
}

/* End a job that did not end. */
static void
reap(pid_t pid)
{
	int status;

	kill(pid, SIGKILL);
	kill(pid, SIGCONT);
	waitpid(pid, &status, 0);
}

static void
read_x(void)
{
	char buf[16];

	signal(SIGTTIN, SIG_DFL);
	_exit(read(slave, buf, sizeof(buf)) == 2 && buf[0] == 'x' ? 0 : 1);
}

static void
read_ignored(void)
{
	char buf[16];

	signal(SIGTTIN, SIG_IGN);
	_exit(read(slave, buf, sizeof(buf)) == -1 && errno == EIO ? 0 : 1);
}

static void
read_caught(void)
{
	struct sigaction sa;
	char buf[16];

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_ttin;
	sigaction(SIGTTIN, &sa, NULL);
	_exit(read(slave, buf, sizeof(buf)) == -1 && errno == EINTR &&
	    got_ttin ? 0 : 1);
}

static void
write_y(void)
{
	signal(SIGTTOU, SIG_DFL);
	_exit(write(slave, "y", 1) == 1 ? 0 : 1);
}

static void
setattr_job(void)
{
	struct termios t;

	signal(SIGTTOU, SIG_DFL);
	tcgetattr(slave, &t);
	_exit(tcsetattr(slave, TCSANOW, &t) == 0 ? 0 : 1);
}

static void
setattr_ignored(void)
{
	struct termios t;

	signal(SIGTTOU, SIG_IGN);
	tcgetattr(slave, &t);
	_exit(tcsetattr(slave, TCSANOW, &t) == 0 ? 0 : 1);
}

static void
set_tostop(int on)
{
	struct termios t;

	tcgetattr(slave, &t);
	if (on)
		t.c_lflag |= TOSTOP;
	else
		t.c_lflag &= ~TOSTOP;
	tcsetattr(slave, TCSANOW, &t);
}

static void
session(void)
{
	char buf[16];
	pid_t pid;
	int status, n;

	if (setsid() == -1 || ioctl(slave, TIOCSCTTY, 0) == -1 ||
	    tcsetpgrp(slave, getpgrp()) == -1) {
		check(0, "the session leader gets the controlling terminal");
		return;
	}
	/* The leader changes the foreground group also from the
	 * background. */
	signal(SIGTTOU, SIG_IGN);

	/* A read in the background stops the job. */
	pid = job(read_x);
	check(wait_report(pid, &status, WUNTRACED) == pid &&
	    WIFSTOPPED(status) && WSTOPSIG(status) == SIGTTIN,
	    "a read in the background stops the job with SIGTTIN");

	/* The foreground group can read while the job is stopped. */
	write(master, "a\n", 2);
	n = read(slave, buf, sizeof(buf));
	check(n == 2 && buf[0] == 'a',
	    "the foreground group reads while a read in the background is "
	    "stopped");

	/* SIGCONT in the background (bg): the read stops the job again. */
	kill(pid, SIGCONT);
	/* The new stop can replace the report of the continue. */
	if (wait_report(pid, &status, WUNTRACED | WCONTINUED) == pid &&
	    WIFCONTINUED(status))
		(void) wait_report(pid, &status, WUNTRACED);
	check(WIFSTOPPED(status) && WSTOPSIG(status) == SIGTTIN,
	    "after SIGCONT in the background, the read stops the job again");

	/* In the foreground, the job continues and gets the input. */
	tcsetpgrp(slave, pid);
	kill(pid, SIGCONT);
	nap(100);
	write(master, "x\n", 2);
	check(wait_report(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0,
	    "in the foreground, the stopped read continues and gets the "
	    "input");
	reap(pid);
	tcsetpgrp(slave, getpgrp());

	/* A job that ignores SIGTTIN gets EIO. */
	pid = job(read_ignored);
	check(wait_report(pid, &status, WUNTRACED) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "a read in the background that ignores SIGTTIN gives EIO");
	reap(pid);

	/* A job that catches SIGTTIN gets EINTR. */
	pid = job(read_caught);
	check(wait_report(pid, &status, WUNTRACED) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "a read in the background that catches SIGTTIN gives EINTR");
	reap(pid);

	/* With TOSTOP, a write in the background stops the job. */
	set_tostop(1);
	pid = job(write_y);
	check(wait_report(pid, &status, WUNTRACED) == pid &&
	    WIFSTOPPED(status) && WSTOPSIG(status) == SIGTTOU,
	    "with TOSTOP, a write in the background stops the job with "
	    "SIGTTOU");
	tcsetpgrp(slave, pid);
	kill(pid, SIGCONT);
	check(wait_report(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0,
	    "in the foreground, the stopped write continues");
	reap(pid);
	tcsetpgrp(slave, getpgrp());
	set_tostop(0);

	/* A change of the settings in the background stops the job. */
	pid = job(setattr_job);
	check(wait_report(pid, &status, WUNTRACED) == pid &&
	    WIFSTOPPED(status) && WSTOPSIG(status) == SIGTTOU,
	    "tcsetattr in the background stops the job with SIGTTOU");
	tcsetpgrp(slave, pid);
	kill(pid, SIGCONT);
	check(wait_report(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0,
	    "in the foreground, the stopped tcsetattr continues");
	reap(pid);
	tcsetpgrp(slave, getpgrp());

	pid = job(setattr_ignored);
	check(wait_report(pid, &status, WUNTRACED) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "tcsetattr in the background that ignores SIGTTOU does not stop");
	reap(pid);

	/* Without TOSTOP, a job in the background writes. */
	pid = job(write_y);
	check(wait_report(pid, &status, WUNTRACED) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "without TOSTOP, a write in the background does not stop");
	reap(pid);
}

int
main(void)
{
	pid_t pid;
	int status;

	if (openpty(&master, &slave, NULL, NULL, NULL) == -1) {
		perror("openpty");
		return 1;
	}
	pid = fork();
	if (pid == 0) {
		alarm(60);
		session();
		_exit(failures != 0);
	}
	close(slave);
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) {
		printf("FAIL  the session leader stopped with a signal\n");
		return 1;
	}
	return WEXITSTATUS(status);
}
