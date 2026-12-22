/*
 * The exit of a socket driver while processes use its sockets must not stop
 * VFS.
 *
 * Root causes of the issues:
 *
 * - calls: when a driver exits, sdev_stop() (minix/servers/vfs/sdev.c) ends
 *   the calls that wait for it. The thread of VFS that did the call can still
 *   run at this time: the thread of close(2) releases the vnode after it sends
 *   the close request. If the process gets its reply before the thread ends,
 *   its next call finds the thread, and VFS stops with "process has two
 *   calls".
 *   The driver can also exit between its reply to socketpair(2) and the time
 *   when the thread runs: sdev_sendrec() must then give an error, because the
 *   map entry of the driver is free. Else an assertion in
 *   make_smap_dev() fails.
 *
 * - exits: a thread of VFS that waits for a driver has the driver in 'w_task',
 *   also after the reply came, until the thread runs again. If the driver
 *   exits in this time, worker_stop_by_endpt() (minix/servers/vfs/worker.c)
 *   must not stop the wait of the thread again: VFS stops with "reply storage
 *   consistency error". This occurs when processes with open sockets exit at
 *   the same time as the driver, for example at the shutdown of the system.
 *
 * Each round starts PROCS processes and stops the service "uds" while they
 * make and close local sockets (calls), or while they exit with open sockets
 * (exits). Then it starts the service again. The socket calls can fail while
 * the service does not run. After the last round, a socket pair must pass
 * data.
 *
 * uds stops when all its sockets are closed. When a daemon (for example
 * dhcpcd) has a socket open, RS kills uds after 2 to 3 seconds. Thus the
 * number of rounds has a limit in time too (ROUND_TIME).
 *
 * Usage: uds_exit [calls | exits]
 */
#include <sys/socket.h>
#include <sys/wait.h>

#include <err.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PROCS	6
#define PAIRS	20
#define ROUNDS	12
#define ROUND_TIME 12	/* start no new round after this time (seconds) */
#define TIME_LIMIT 60	/* seconds */

/* Make and close socket pairs until a signal ends the process. */
static void
use_sockets(void)
{
	int fd[2];

	for (;;) {
		if (socketpair(AF_LOCAL, SOCK_STREAM, 0, fd) != 0)
			continue;
		(void) close(fd[0]);
		(void) close(fd[1]);
	}
}

/* Open sockets and wait for the signal that ends the process. */
static void
hold_sockets(void)
{
	int i, fd[2];

	for (i = 0; i < PAIRS; i++)
		(void) socketpair(AF_LOCAL, SOCK_STREAM, 0, fd);
	for (;;)
		(void) pause();
}

static void
round_of(int exits, int n)
{
	pid_t pids[PROCS], down;
	int i, st;

	for (i = 0; i < PROCS; i++) {
		if ((pids[i] = fork()) < 0)
			err(1, "fork");
		if (pids[i] == 0) {
			(void) alarm(TIME_LIMIT);
			if (exits)
				hold_sockets();
			use_sockets();
		}
	}
	usleep(50000);
	if ((down = fork()) < 0)
		err(1, "fork");
	if (down == 0) {
		execlp("minix-service", "minix-service", "down", "uds",
		    (char *) NULL);
		_exit(127);
	}
	/* The time from the start of the command to the exit of the driver is
	 * not known: each round uses a different time.
	 */
	if (exits)
		usleep(n * 1000);
	else if (waitpid(down, &st, 0) != down)
		err(1, "waitpid");
	for (i = 0; i < PROCS; i++)
		(void) kill(pids[i], SIGKILL);
	for (i = 0; i < PROCS; i++)
		if (waitpid(pids[i], &st, 0) != pids[i])
			err(1, "waitpid");
	if (exits && waitpid(down, &st, 0) != down)
		err(1, "waitpid");
}

static int
start_uds(void)
{
	int i;

	for (i = 0; i < 50; i++) {
		if (system("minix-service up /service/uds "
		    ">/dev/null 2>&1") == 0)
			return 1;
		usleep(100000);
	}
	return 0;
}

int
main(int argc, char **argv)
{
	int exits, n, i, rounds = 0, fd[2];
	time_t start;
	char c = 0;

	(void) alarm(TIME_LIMIT);
	for (exits = 0; exits < 2; exits++) {
		if (argc > 1 && strcmp(argv[1], exits ? "exits" : "calls") != 0)
			continue;
		start = time(NULL);
		for (n = 0; n < ROUNDS && time(NULL) - start < ROUND_TIME;
		    n++) {
			round_of(exits, n);
			if (!start_uds()) {
				printf("FAIL: round %d: uds did not start\n", n);
				return 1;
			}
			rounds++;
		}
	}
	for (i = 0; i < 50 && socketpair(AF_LOCAL, SOCK_STREAM, 0, fd) != 0; i++)
		usleep(100000);
	if (i == 50 || write(fd[0], "x", 1) != 1 || read(fd[1], &c, 1) != 1 ||
	    c != 'x') {
		printf("FAIL: a socket pair does not pass data\n");
		return 1;
	}
	printf("ok: VFS runs after each exit of uds (%d)\n", rounds);
	return 0;
}
