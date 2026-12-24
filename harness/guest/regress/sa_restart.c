/*
 * Checks SA_RESTART: a call that a caught signal interrupts before it did any
 * work starts again after the handler when the handler has SA_RESTART (also
 * with signal(3), which sets SA_RESTART): a read of a pipe or of a socket, and
 * waitpid(2). Without SA_RESTART, the call ends with EINTR. select(2) always
 * ends with EINTR.
 *
 * Root cause: VFS and PM ended each interrupted call with EINTR and did not
 * look at SA_RESTART. FreeBSD dump(8) stopped with "error reading command
 * pipe: Interrupted system call": its workers signal each other while they
 * read their command sockets.
 */
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
static volatile sig_atomic_t caught;

static void
handler(int signo)
{
	(void)signo;
	caught++;
}

static void
fail(const char *what, ssize_t r, int error)
{
	printf("FAIL: %s: result %zd, %s\n", what, r, r < 0 ? strerror(error) :
	    "no error");
	failures++;
}

static void
set_handler(int how)
{
	struct sigaction sa;

	if (how == 's') {
		signal(SIGUSR1, handler);
		return;
	}
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handler;
	sa.sa_flags = how == 'r' ? SA_RESTART : 0;
	sigaction(SIGUSR1, &sa, NULL);
}

/* A child signals the parent, and later writes 'data' into the pipe. */
static pid_t
signal_then_write(int fd, const char *data)
{
	pid_t parent = getpid(), pid;

	if ((pid = fork()) == 0) {
		usleep(200000);
		kill(parent, SIGUSR1);
		usleep(200000);
		if (data != NULL)
			write(fd, data, strlen(data));
		_exit(0);
	}
	return pid;
}

static void
check_read(int how, int sock)
{
	char buf[8];
	int p[2], error;
	ssize_t r;
	pid_t pid;
	char what[64];

	set_handler(how);
	if (sock)
		socketpair(AF_UNIX, SOCK_STREAM, 0, p);
	else
		pipe(p);
	caught = 0;
	pid = signal_then_write(p[1], "x");
	r = read(p[0], buf, sizeof(buf));
	error = errno;
	snprintf(what, sizeof(what), "read of a %s, %s",
	    sock ? "socket" : "pipe", how == 's' ? "signal(3)" : how == 'r' ? "SA_RESTART" :
	    "no SA_RESTART");
	if (!caught)
		fail(what, -1, EINVAL);
	else if (how == 'n' ? !(r < 0 && error == EINTR) : r != 1)
		fail(what, r, error);
	waitpid(pid, NULL, 0);
	close(p[0]);
	close(p[1]);
}

static void
check_wait(void)
{
	pid_t parent = getpid(), pid, r;
	int status, error;

	set_handler('r');
	caught = 0;
	if ((pid = fork()) == 0) {
		usleep(200000);
		kill(parent, SIGUSR1);
		usleep(200000);
		_exit(7);
	}
	r = waitpid(pid, &status, 0);
	error = errno;
	if (!caught || r != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 7)
		fail("waitpid with SA_RESTART", r, error);
}

static void
check_select(void)
{
	fd_set set;
	int p[2], r, error;
	pid_t pid;

	set_handler('r');
	pipe(p);
	caught = 0;
	pid = signal_then_write(p[1], "x");
	FD_ZERO(&set);
	FD_SET(p[0], &set);
	r = select(p[0] + 1, &set, NULL, NULL, NULL);
	error = errno;
	if (!caught || !(r < 0 && error == EINTR))
		fail("select with SA_RESTART gives EINTR", r, error);
	waitpid(pid, NULL, 0);
	close(p[0]);
	close(p[1]);
}

int
main(void)
{
	alarm(30);
	check_read('s', 0);
	check_read('r', 0);
	check_read('n', 0);
	check_read('r', 1);
	check_read('n', 1);
	check_wait();
	check_select();
	if (failures == 0)
		printf("PASS: SA_RESTART\n");
	return failures != 0;
}
