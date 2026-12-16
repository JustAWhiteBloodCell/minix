/*
 * Check that a named pipe has a correct PFS node when a process opens it
 * while VFS releases it.
 *
 * VFS maps a named pipe to a node of PFS, which holds the data. When the
 * last user closes the pipe, VFS releases the node of the file system and
 * the PFS node; PFS frees the PFS node. A lookup in an other VFS thread can
 * find the vnode while VFS releases it, and use the vnode again. Then the
 * vnode must not refer to the PFS node that PFS freed: a read or write
 * fails with EINVAL.
 *
 * Child processes open and close the pipe in a loop (the open fails with
 * ENXIO, because there is no reader, but VFS maps the pipe and releases it
 * again). The parent opens the pipe for read and write, writes and reads a
 * few bytes, and closes it, in a loop. The program exits with status 0 only
 * if each write and read is correct.
 *
 * Run the program in a directory of a disk file system (for example
 * /usr/tmp): the put of the MFS node takes time there, and the window for
 * the lookup is larger.
 */
#include <sys/stat.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FIFO_NAME	"fifo_reopen.fifo"
#define SECONDS		10
#define CLOSERS		4

int main(void)
{
	char out[8] = "abcdefg", in[8];
	int i, rfd, wfd, rounds = 0, failures = 0;
	time_t end;
	pid_t pid[CLOSERS];
	ssize_t r;

	unlink(FIFO_NAME);
	if (mkfifo(FIFO_NAME, 0666) < 0) {
		perror("mkfifo");
		return 2;
	}

	for (i = 0; i < CLOSERS; i++) {
		if ((pid[i] = fork()) == 0) {
			int fd;

			for (;;) {
				fd = open(FIFO_NAME, O_WRONLY | O_NONBLOCK);
				if (fd >= 0)
					close(fd);
			}
		}
	}

	end = time(NULL) + SECONDS;
	while (time(NULL) < end && failures < 5) {
		rounds++;
		if ((rfd = open(FIFO_NAME, O_RDONLY | O_NONBLOCK)) < 0) {
			printf("open for read: %s\n", strerror(errno));
			failures++;
			continue;
		}
		if ((wfd = open(FIFO_NAME, O_WRONLY | O_NONBLOCK)) < 0) {
			printf("open for write: %s\n", strerror(errno));
			failures++;
			close(rfd);
			continue;
		}
		if ((r = write(wfd, out, sizeof(out))) != sizeof(out)) {
			printf("round %d: write returned %zd: %s\n", rounds, r,
			    r < 0 ? strerror(errno) : "short write");
			failures++;
		} else if ((r = read(rfd, in, sizeof(in))) != sizeof(in) ||
		    memcmp(in, out, sizeof(in)) != 0) {
			printf("round %d: read returned %zd: %s\n", rounds, r,
			    r < 0 ? strerror(errno) : "bad data");
			failures++;
		}
		close(wfd);
		close(rfd);
	}

	for (i = 0; i < CLOSERS; i++) {
		kill(pid[i], SIGKILL);
		waitpid(pid[i], NULL, 0);
	}
	unlink(FIFO_NAME);
	printf("%d rounds, %d failures\n", rounds, failures);
	return failures == 0 ? 0 : 1;
}
