/*
 * A terminal has a foreground process group, and the interrupt character
 * (Ctrl+C) sends SIGINT to that group.
 *
 * A shell with job control (ksh, bash) puts each job in its own process
 * group and makes that group the foreground group with tcsetpgrp(3). If the
 * terminal does not keep a foreground group, tcgetpgrp(3) and tcsetpgrp(3)
 * fail, and Ctrl+C goes to the group of the shell, not to the job.
 *
 * A process group is a part of a session: setpgid(2) does not make a new
 * session, and the process keeps its controlling terminal. A shell can make
 * only a group of its own session the foreground group.
 *
 * The test makes a session on a pseudo-terminal. The session leader puts a
 * child in a new process group and makes it the foreground group. Then the
 * test writes Ctrl+Z to the master side: SIGTSTP must stop the child, and
 * SIGCONT continues it. Then the test writes Ctrl+C: SIGINT must end the
 * child, and the session leader must not get SIGINT.
 */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <util.h>

static volatile sig_atomic_t leader_sigint;

static void
on_sigint(int sig)
{
	(void)sig;
	leader_sigint = 1;
}

/* Exit codes of the session leader. */
enum {
	OK_DONE = 0,
	E_SETSID = 10,
	E_CTTY,
	E_GETPGRP_LEADER,
	E_FORK,
	E_JOB_SESSION,
	E_OTHER_SESSION,
	E_SETPGRP,
	E_GETPGRP_JOB,
	E_JOB_TSTP,
	E_JOB_STATUS,
	E_LEADER_SIGINT,
	E_RESTORE
};

static const char *const leader_error[] = {
	[E_SETSID] = "setsid failed",
	[E_CTTY] = "TIOCSCTTY failed",
	[E_GETPGRP_LEADER] = "tcgetpgrp does not give the group of the "
	    "session leader",
	[E_FORK] = "fork failed",
	[E_JOB_SESSION] = "after setpgid, the job is not in the session of "
	    "its parent, or it does not have the controlling terminal",
	[E_OTHER_SESSION] = "tcsetpgrp to a group of an other session does "
	    "not give EPERM",
	[E_SETPGRP] = "tcsetpgrp to the group of the job failed",
	[E_GETPGRP_JOB] = "tcgetpgrp does not give the group of the job",
	[E_JOB_TSTP] = "Ctrl+Z did not stop the job in the foreground group "
	    "with SIGTSTP",
	[E_JOB_STATUS] = "SIGINT did not stop the job in the foreground group",
	[E_LEADER_SIGINT] = "the session leader got SIGINT, but its group is "
	    "not the foreground group",
	[E_RESTORE] = "tcsetpgrp back to the group of the session leader "
	    "failed",
};

static int
leader(int slave, int ready)
{
	struct sigaction sa;
	pid_t job;
	int status, pipefd[2];
	char c;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sigint;
	sigaction(SIGINT, &sa, NULL);
	/* tcsetpgrp from a process that is not in the foreground group can
	 * send SIGTTOU. The session leader ignores it, as a shell does. */
	signal(SIGTTOU, SIG_IGN);

	if (setsid() == -1)
		return E_SETSID;
	if (ioctl(slave, TIOCSCTTY, 0) == -1)
		return E_CTTY;
	if (tcgetpgrp(slave) != getpid())
		return E_GETPGRP_LEADER;

	if (pipe(pipefd) == -1)
		return E_FORK;
	job = fork();
	if (job == -1)
		return E_FORK;
	if (job == 0) {
		pid_t leader_pid = getppid();

		signal(SIGINT, SIG_DFL);
		/* A shell can start the test with SIGTSTP ignored. */
		signal(SIGTSTP, SIG_DFL);
		close(pipefd[0]);
		/* The parent of the test reads the pipe until its end. If
		 * the test fails, the job must not stay. */
		close(ready);
		alarm(30);
		/* The job is in a new group of the same session, and it still
		 * has the controlling terminal: the foreground group is the
		 * group of the session leader. */
		if (setpgid(0, 0) == 0 && getpgrp() == getpid() &&
		    getsid(0) == leader_pid && tcgetpgrp(slave) == leader_pid)
			write(pipefd[1], "r", 1);
		else
			write(pipefd[1], "x", 1);
		for (;;)
			pause();
	}
	close(pipefd[1]);
	/* The job is in its group when it writes to the pipe. */
	if (read(pipefd[0], &c, 1) != 1)
		return E_FORK;
	if (c != 'r') {
		kill(job, SIGKILL);
		return E_JOB_SESSION;
	}
	/* The group of the test program is in an other session. */
	errno = 0;
	if (tcsetpgrp(slave, getpgid(getppid())) != -1 || errno != EPERM) {
		kill(job, SIGKILL);
		return E_OTHER_SESSION;
	}
	if (tcsetpgrp(slave, job) == -1) {
		kill(job, SIGKILL);
		return E_SETPGRP;
	}
	if (tcgetpgrp(slave) != job) {
		kill(job, SIGKILL);
		return E_GETPGRP_JOB;
	}

	/* Tell the parent to write Ctrl+Z. */
	write(ready, "z", 1);
	alarm(10);
	if (waitpid(job, &status, WUNTRACED) != job || !WIFSTOPPED(status) ||
	    WSTOPSIG(status) != SIGTSTP) {
		kill(job, SIGKILL);
		return E_JOB_TSTP;
	}
	alarm(0);
	kill(job, SIGCONT);

	/* Tell the parent to write Ctrl+C. */
	write(ready, "r", 1);

	alarm(10);
	if (waitpid(job, &status, 0) != job ||
	    !WIFSIGNALED(status) || WTERMSIG(status) != SIGINT) {
		kill(job, SIGKILL);
		return E_JOB_STATUS;
	}
	alarm(0);
	if (leader_sigint)
		return E_LEADER_SIGINT;
	if (tcsetpgrp(slave, getpid()) == -1)
		return E_RESTORE;
	return OK_DONE;
}

int
main(void)
{
	int master, slave, other, status, failures = 0, pipefd[2];
	char name[64], c;
	pid_t pid;

	if (openpty(&master, &slave, name, NULL, NULL) == -1) {
		perror("openpty");
		return 1;
	}

	/* The test program does not have this terminal as its controlling
	 * terminal: tcgetpgrp must fail with ENOTTY. */
	other = open(name, O_RDWR | O_NOCTTY);
	errno = 0;
	if (other == -1 || tcgetpgrp(other) != -1 || errno != ENOTTY) {
		printf("FAIL  tcgetpgrp on a terminal that is not the "
		    "controlling terminal gives ENOTTY (errno %d)\n", errno);
		failures++;
	} else
		printf("PASS  tcgetpgrp on a terminal that is not the "
		    "controlling terminal gives ENOTTY\n");
	if (other != -1)
		close(other);

	if (pipe(pipefd) == -1) {
		perror("pipe");
		return 1;
	}
	pid = fork();
	if (pid == -1) {
		perror("fork");
		return 1;
	}
	if (pid == 0) {
		close(master);
		close(pipefd[0]);
		_exit(leader(slave, pipefd[1]));
	}
	close(slave);
	close(pipefd[1]);

	if (read(pipefd[0], &c, 1) == 1)
		write(master, "\032", 1);
	if (read(pipefd[0], &c, 1) == 1)
		write(master, "\003", 1);

	if (waitpid(pid, &status, 0) != pid) {
		perror("waitpid");
		return 1;
	}
	if (WIFEXITED(status) && WEXITSTATUS(status) == OK_DONE) {
		printf("PASS  Ctrl+Z and Ctrl+C send SIGTSTP and SIGINT to "
		    "the foreground process group of the terminal\n");
	} else {
		int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;

		printf("FAIL  Ctrl+Z and Ctrl+C send SIGTSTP and SIGINT to "
		    "the foreground process group of the terminal: %s\n",
		    code >= E_SETSID && code <= E_RESTORE ?
		    leader_error[code] : "the session leader stopped with a "
		    "signal");
		if (WIFSIGNALED(status))
			printf("      signal %d\n", WTERMSIG(status));
		failures++;
	}
	return failures != 0;
}
