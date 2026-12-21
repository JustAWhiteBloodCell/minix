/*
 * sock_close_reuse: socket(2) does not fail while a different process that
 * exits closes a socket of the same driver.
 *
 * Root cause of the failure: close_filp() in VFS sent the close to the
 * socket driver (sdev_close()) while the filp still had the mode of an open
 * socket. For the close at exit, exec and dup2(2), the VFS worker waits for
 * the reply of the driver without the VFS lock. The driver frees the socket
 * ID when it handles the close, so a socket(2) call on a different VFS
 * worker can get the same ID back. The check of make_sock_fd() then found
 * the filp of the old socket and socket(2) failed with EIO (console: "VFS: socket driver ... generated
 * in-use socket ID!"). POSIX test 90 saw this in subtest 4.
 *
 * The check: NPROC processes run a loop for SECONDS seconds. In each round,
 * a process makes a child that opens an AF_UNIX socket and exits without a
 * close (thus VFS closes the socket at the exit), and the process opens and
 * closes a socket. A process writes a FAIL line for the first failed
 * socket(2) call. The failure needs at least two CPUs.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NPROC		4
#define SECONDS		10
#define TIME_LIMIT	60	/* seconds */

static int
child(int id)
{
	time_t end = time(NULL) + SECONDS;
	long calls = 0;
	pid_t pid;
	int fd, status;

	while (time(NULL) < end) {
		if ((pid = fork()) < 0) {
			printf("FAIL: process %d: fork failed: %s\n", id,
			    strerror(errno));
			return 1;
		}
		if (pid == 0) {
			if (socket(AF_UNIX, SOCK_STREAM, 0) < 0) {
				printf("FAIL: process %d: socket(2) in a child "
				    "failed: %s\n", id, strerror(errno));
				_exit(1);
			}
			_exit(0);
		}
		if ((fd = socket(AF_UNIX, SOCK_STREAM, 0)) < 0) {
			printf("FAIL: process %d: socket(2) call %ld failed: "
			    "%s\n", id, calls, strerror(errno));
			return 1;
		}
		if (close(fd) != 0) {
			printf("FAIL: process %d: close(2) failed: %s\n", id,
			    strerror(errno));
			return 1;
		}
		if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
		    WEXITSTATUS(status) != 0)
			return 1;
		calls++;
	}
	return 0;
}

int
main(void)
{
	pid_t pid;
	int i, status, failed = 0;

	alarm(TIME_LIMIT);
	fflush(stdout);
	for (i = 0; i < NPROC; i++) {
		if ((pid = fork()) < 0) {
			perror("fork");
			return 1;
		}
		if (pid == 0)
			_exit(child(i));
	}
	for (i = 0; i < NPROC; i++) {
		if (wait(&status) < 0) {
			perror("wait");
			return 1;
		}
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
			failed = 1;
	}
	if (failed)
		return 1;
	printf("socket close and reuse: ok (%d processes, %d s)\n", NPROC,
	    SECONDS);
	return 0;
}
