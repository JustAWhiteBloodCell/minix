/*
 * Check that VFS keeps the order of its messages when a thread of VFS waits a
 * long time for its CPU.
 *
 * The threads of VFS handle the messages of drivers and services in the order
 * in which the kernel gave them: a thread waits until the earlier messages are
 * done (msg_wait() in threads.c). Root cause of the issue: this wait had a limit
 * of 1 s. A thread with an earlier message is ready, but does not run while
 * processes of a higher priority use its CPU, and this can take some seconds.
 * At the limit, VFS wrote "VFS: message N is not done" and handled the later
 * messages first: for example the later one of two replies of a driver.
 *
 * The program starts, ROUNDS times, for ROUND_S seconds:
 * - BUSY_PER_CPU busy processes for each CPU, with a higher priority than VFS.
 *   Each round has new ones: the scheduler lowers a busy process by one queue
 *   for each quantum that it uses;
 * - POLLERS processes that call poll(2) with a short time-out: VFS sets an
 *   alarm, and the clock notifies the main thread of VFS, on the boot CPU;
 * - CALLERS processes that make and remove a file: VFS handles the unlink(2)
 *   in the order of the messages.
 * Then it looks for the message of VFS in the part of the system log that came
 * in this time. Without the fix, the message came in approximately one of two
 * runs.
 *
 * Usage: vfs_late_thread
 */
#include <sys/param.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

#include <err.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ROUNDS		4
#define ROUND_S		3
#define BUSY_PER_CPU	2
#define POLLERS		2
#define CALLERS		8
#define MAX_CPUS	16
#define NICE_BUSY	(-15)	/* queue 1 */
#define NICE_PARENT	(-20)	/* queue 0: the program can end the round */
#define LOG_FILE	"/var/log/messages"
#define LOG_TEXT	"is not done in"

static pid_t children[MAX_CPUS * BUSY_PER_CPU + POLLERS + CALLERS];
static int nchildren;

static void
do_busy(int n)
{
	for (;;)
		;
}

static void
do_poll(int n)
{
	struct pollfd pfd;
	int fds[2];

	if (pipe(fds) == -1)
		err(1, "pipe");
	pfd.fd = fds[0];
	pfd.events = POLLIN;
	for (;;)
		(void)poll(&pfd, 1, 5);
}

static void
do_call(int n)
{
	char name[64];
	int fd;

	snprintf(name, sizeof(name), "/tmp/vfs_late_thread.%d", n);
	for (;;) {
		if ((fd = open(name, O_RDWR | O_CREAT, 0600)) != -1)
			close(fd);
		(void)unlink(name);
	}
}

static void
start(void (*f)(int), int n, int prio)
{
	pid_t pid;

	if ((pid = fork()) == -1)
		err(1, "fork");
	if (pid == 0) {
		alarm(10 * ROUND_S);
		if (setpriority(PRIO_PROCESS, 0, prio) == -1)
			err(1, "setpriority");
		f(n);
		_exit(0);
	}
	children[nchildren++] = pid;
}

int
main(void)
{
	int mib[2] = { CTL_HW, HW_NCPU };
	size_t len = sizeof(int);
	int ncpu, i, r, found = 0;
	char line[1024];
	off_t from;
	FILE *f;

	if (sysctl(mib, 2, &ncpu, &len, NULL, 0) != 0 || ncpu < 1)
		ncpu = 1;
	if (ncpu > MAX_CPUS)
		ncpu = MAX_CPUS;
	if ((f = fopen(LOG_FILE, "r")) == NULL)
		err(1, "%s", LOG_FILE);
	(void)fseeko(f, 0, SEEK_END);
	from = ftello(f);
	if (setpriority(PRIO_PROCESS, 0, NICE_PARENT) == -1)
		err(1, "setpriority");

	for (r = 0; r < ROUNDS; r++) {
		nchildren = 0;
		for (i = 0; i < POLLERS; i++)
			start(do_poll, i, 0);
		for (i = 0; i < CALLERS; i++)
			start(do_call, i, 0);
		for (i = 0; i < ncpu * BUSY_PER_CPU; i++)
			start(do_busy, i, NICE_BUSY);
		sleep(ROUND_S);
		for (i = 0; i < nchildren; i++)
			kill(children[i], SIGKILL);
		while (wait(NULL) > 0)
			;
	}
	for (i = 0; i < CALLERS; i++) {
		snprintf(line, sizeof(line), "/tmp/vfs_late_thread.%d", i);
		(void)unlink(line);
	}

	sleep(2);		/* for syslogd */
	(void)fseeko(f, from, SEEK_SET);
	while (fgets(line, sizeof(line), f) != NULL)
		if (strstr(line, LOG_TEXT) != NULL)
			found++;
	if (found != 0)
		printf("FAIL: VFS did not keep the order of its messages %d times\n", found);
	else
		printf("ok: VFS kept the order of its messages\n");
	return found != 0;
}
