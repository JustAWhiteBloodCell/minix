/*
 * A select or poll on the read end of a pipe must not return when a
 * descriptor of the write end closes while a different descriptor of the
 * same write end stays open.
 *
 * Root cause: close_filp in VFS released the processes that waited or
 * selected on the other end of a pipe at each close of a pipe descriptor.
 * The release marks each selector as ready without a check. Thus when a
 * child closed one of two descriptors of the write end (closefrom after
 * dup2, or close-on-exec), poll in the parent reported the empty read end
 * as readable, and the read that followed blocked. sshd-session (the
 * monitor) stopped this way in the read of the log pipe of sshd-auth.
 * close_filp now releases the other end only when the last reader or
 * the last writer goes.
 */
#include <sys/wait.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DUP_FD	20

static int failures;

int
main(void)
{
	struct pollfd pfd;
	int p[2], r, status;
	pid_t pid;
	char c;

	alarm(30);
	if (pipe(p) == -1) {
		printf("FAIL: pipe: %s\n", strerror(errno));
		return 1;
	}
	if ((pid = fork()) == -1) {
		printf("FAIL: fork: %s\n", strerror(errno));
		return 1;
	}
	if (pid == 0) {
		struct timespec ts = { 0, 300 * 1000 * 1000 };

		/* Two descriptors of the write end: close one of them while
		 * the parent waits in poll, then write with the other.
		 */
		if (dup2(p[1], DUP_FD) == -1)
			_exit(2);
		close(p[0]);
		nanosleep(&ts, NULL);
		close(p[1]);
		sleep(2);
		if (write(DUP_FD, "x", 1) != 1)
			_exit(3);
		_exit(0);
	}
	close(p[1]);

	/* The child closes p[1] after 0.3 seconds and writes after 2.3
	 * seconds: the poll must time out after 1.5 seconds.
	 */
	pfd.fd = p[0];
	pfd.events = POLLIN;
	pfd.revents = 0;
	r = poll(&pfd, 1, 1500);
	if (r != 0) {
		printf("FAIL: poll on an empty pipe with a writer gives %d "
		    "(%s), revents 0x%x after the close of a duplicate of the "
		    "write end; expected 0 (time-out)\n", r,
		    r == -1 ? strerror(errno) : "no error", pfd.revents);
		failures++;
	}

	/* The byte of the child comes through the other descriptor. */
	pfd.revents = 0;
	r = poll(&pfd, 1, 10000);
	if (r != 1 || !(pfd.revents & POLLIN)) {
		printf("FAIL: poll for the byte of the child gives %d, "
		    "revents 0x%x; expected 1, POLLIN\n", r, pfd.revents);
		failures++;
	} else if ((r = read(p[0], &c, 1)) != 1 || c != 'x') {
		printf("FAIL: read of the byte of the child gives %d\n", r);
		failures++;
	}

	/* The child exits: no writer stays, and the read end gives the end
	 * of the file.
	 */
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		printf("FAIL: the child did not exit with status 0\n");
		failures++;
	}
	pfd.revents = 0;
	r = poll(&pfd, 1, 5000);
	if (r != 1 || !(pfd.revents & POLLIN) || read(p[0], &c, 1) != 0) {
		printf("FAIL: poll and read after the last writer went do "
		    "not give the end of the file (poll %d, revents 0x%x)\n",
		    r, pfd.revents);
		failures++;
	}

	if (failures == 0)
		printf("poll on a pipe after the close of a duplicate of the "
		    "write end: ok\n");
	return failures != 0;
}
