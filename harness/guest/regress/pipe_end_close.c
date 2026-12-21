/*
 * pipe_end_close: the last close of one end of a pipe releases the
 * processes that wait on the other end.
 *
 * A writer that waits in write(2) on a full pipe must get EPIPE (and
 * SIGPIPE) when the last reader closes the pipe. A reader that waits in
 * read(2) on an empty pipe must get the end of the file (0) when the last
 * writer closes the pipe. The check does each close with close(2) and with
 * the exit of the process.
 *
 * Root cause of the issue: close_filp() in VFS marked the filp closed
 * (filp_mode = FILP_CLOSED, which is 0) before it found the end of the pipe
 * from filp_mode. Each last close was then the close of the write end: a
 * writer that waited when the last reader closed did not get EPIPE. Posix
 * test68 did not end; in this check, the write gave the count of the bytes
 * in the pipe.
 */
#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failed;

static void
on_alarm(int sig)
{
	(void)sig;
}

static void
on_pipe(int sig)
{
	(void)sig;
}

/* Fork a child that keeps end 'keep' of 'pfd' for a short time, then
 * closes it with close(2) or with exit.
 */
static pid_t
closer(int pfd[2], int keep, int by_exit)
{
	pid_t pid;

	if ((pid = fork()) == -1) {
		perror("fork");
		exit(1);
	}
	if (pid == 0) {
		close(pfd[1 - keep]);
		usleep(300000);		/* let the parent wait */
		if (!by_exit) {
			close(pfd[keep]);
			usleep(300000);
		}
		_exit(0);
	}
	close(pfd[keep]);
	return pid;
}

static void
check_writer(int by_exit)
{
	static char buf[256 * 1024];	/* more than the pipe holds */
	const char *how = by_exit ? "exit" : "close(2)";
	int pfd[2], status;
	ssize_t r;
	pid_t pid;

	if (pipe(pfd) == -1) {
		perror("pipe");
		exit(1);
	}
	pid = closer(pfd, 0, by_exit);
	alarm(5);
	r = write(pfd[1], buf, sizeof(buf));
	alarm(0);
	if (r != -1 || errno != EPIPE) {
		printf("FAIL: the last reader went (%s), the waiting write "
		    "gave %zd (%s), not EPIPE\n", how, r,
		    r == -1 ? strerror(errno) : "no error");
		failed = 1;
	}
	close(pfd[1]);
	waitpid(pid, &status, 0);
}

static void
check_reader(int by_exit)
{
	const char *how = by_exit ? "exit" : "close(2)";
	int pfd[2], status;
	ssize_t r;
	pid_t pid;
	char c;

	if (pipe(pfd) == -1) {
		perror("pipe");
		exit(1);
	}
	pid = closer(pfd, 1, by_exit);
	alarm(5);
	r = read(pfd[0], &c, 1);
	alarm(0);
	if (r != 0) {
		printf("FAIL: the last writer went (%s), the waiting read "
		    "gave %zd (%s), not 0\n", how, r,
		    r == -1 ? strerror(errno) : "data");
		failed = 1;
	}
	close(pfd[0]);
	waitpid(pid, &status, 0);
}

int
main(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_alarm;	/* no SA_RESTART: EINTR ends a wait */
	sigaction(SIGALRM, &sa, NULL);
	sa.sa_handler = on_pipe;
	sigaction(SIGPIPE, &sa, NULL);

	check_writer(0);
	check_writer(1);
	check_reader(0);
	check_reader(1);
	if (failed)
		return 1;
	printf("pipe end close: ok\n");
	return 0;
}
