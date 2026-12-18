/*
 * mxhrun: run one command of the harness agent, with a time limit and a
 * cancel request.
 *
 * Usage: mxhrun SECONDS SCRIPT
 *
 * The agent shell reads the commands of the host from the serial port
 * (stdin). mxhrun runs "/bin/sh SCRIPT" with stdin from /dev/null, and
 * reads stdin itself while the command runs. If a line ": MXH_CANCEL"
 * comes, or the command runs for more than SECONDS (0: no limit), mxhrun
 * stops the command and all the processes that it started, and exits with
 * the status 137. Else mxhrun exits with the exit status of the command.
 *
 * The host sends ": MXH_CANCEL" before each command. Only one host process
 * uses the agent at a time (a lock on the host). Thus a command that still
 * runs at that time is from a host process that stopped, and nobody reads
 * its output. For the shell, the line is a command that does nothing.
 *
 * mxhrun reads stdin one byte at a time: the bytes after the cancel line
 * stay in the terminal for the shell.
 */
#include <sys/types.h>
#include <sys/select.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CANCEL_LINE	": MXH_CANCEL"
#define KILLED_STATUS	137	/* 128 + SIGKILL, as the shell reports it */
#define MAX_PROCS	1024

static int sigchld_pipe[2];

static void
on_sigchld(int sig)
{
	int saved = errno;

	(void)sig;
	(void)write(sigchld_pipe[1], "", 1);
	errno = saved;
}

/*
 * Kill the process 'root' and all its descendants. Stop each one first, so
 * that no process starts a new child while the others are killed.
 */
static void
kill_tree(pid_t root)
{
	static struct kinfo_proc2 procs[MAX_PROCS];
	int mib[6] = { CTL_KERN, KERN_PROC2, KERN_PROC_ALL, 0,
	    sizeof(struct kinfo_proc2), MAX_PROCS };
	pid_t tree[MAX_PROCS];
	size_t len = sizeof(procs);
	int i, n, count = 1, grew;

	tree[0] = root;
	if (sysctl(mib, 6, procs, &len, NULL, 0) == 0) {
		n = len / sizeof(procs[0]);
		do {
			grew = 0;
			for (i = 0; i < n && count < MAX_PROCS; i++) {
				int j, in = 0, parent = 0;

				for (j = 0; j < count; j++) {
					in |= procs[i].p_pid == tree[j];
					parent |= procs[i].p_ppid == tree[j];
				}
				if (parent && !in) {
					tree[count++] = procs[i].p_pid;
					grew = 1;
				}
			}
		} while (grew);
	}
	for (i = 0; i < count; i++)
		kill(tree[i], SIGSTOP);
	for (i = 0; i < count; i++)
		kill(tree[i], SIGKILL);
}

/*
 * Return the monotonic time in seconds. The time-out must not change when
 * a command sets the real time, for example with date(1).
 */
static time_t
now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec;
}

int
main(int argc, char **argv)
{
	char line[sizeof(CANCEL_LINE) + 1];
	size_t used = 0;
	time_t deadline;
	long seconds;
	pid_t pid;
	int status;

	if (argc != 3) {
		fprintf(stderr, "usage: mxhrun SECONDS SCRIPT\n");
		return 2;
	}
	seconds = atol(argv[1]);
	deadline = seconds > 0 ? now() + seconds : 0;

	if (pipe(sigchld_pipe) != 0)
		return 2;
	fcntl(sigchld_pipe[0], F_SETFL, O_NONBLOCK);
	fcntl(sigchld_pipe[1], F_SETFL, O_NONBLOCK);
	signal(SIGCHLD, on_sigchld);

	if ((pid = fork()) == -1)
		return 2;
	if (pid == 0) {
		int null = open("/dev/null", O_RDONLY);

		dup2(null, STDIN_FILENO);
		close(null);
		close(sigchld_pipe[0]);
		close(sigchld_pipe[1]);
		signal(SIGCHLD, SIG_DFL);
		/* The agent shell has empty prompts for the framing of the
		 * harness. The commands do not get them: an interactive shell
		 * that a command starts, for example in an xterm, must show
		 * its prompt. */
		unsetenv("PS1");
		unsetenv("PS2");
		execl("/bin/sh", "sh", argv[2], (char *)NULL);
		_exit(127);
	}

	for (;;) {
		struct timeval tv = { 1, 0 };
		fd_set fds;
		char c;

		if (waitpid(pid, &status, WNOHANG) == pid)
			break;
		if (deadline && now() >= deadline) {
			kill_tree(pid);
			waitpid(pid, &status, 0);
			return KILLED_STATUS;
		}
		FD_ZERO(&fds);
		FD_SET(STDIN_FILENO, &fds);
		FD_SET(sigchld_pipe[0], &fds);
		if (select(sigchld_pipe[0] + 1, &fds, NULL, NULL, &tv) <= 0)
			continue;
		if (FD_ISSET(sigchld_pipe[0], &fds))
			while (read(sigchld_pipe[0], &c, 1) == 1)
				;
		if (!FD_ISSET(STDIN_FILENO, &fds) ||
		    read(STDIN_FILENO, &c, 1) != 1)
			continue;
		if (c != '\n' && c != '\r') {
			if (used < sizeof(line) - 1)
				line[used++] = c;
			continue;
		}
		line[used] = '\0';
		used = 0;
		if (strcmp(line, CANCEL_LINE) == 0) {
			kill_tree(pid);
			waitpid(pid, &status, 0);
			return KILLED_STATUS;
		}
	}
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	return 128 + WTERMSIG(status);
}
