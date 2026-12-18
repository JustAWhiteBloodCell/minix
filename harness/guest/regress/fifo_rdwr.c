/*
 * Open a named pipe for read and write (O_RDWR).
 *
 * The open file is a reader and a writer of the pipe. Thus the open does
 * not wait for an other process, and an open that waits for the other end
 * continues. A read of the empty pipe does not see the end of the file,
 * because a writer is open. Shells (bash) and services open a FIFO with
 * O_RDWR to keep it open with no other process.
 *
 * VFS gave ENXIO for each O_RDWR open of a pipe.
 */
#include <sys/stat.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define FIFO "/tmp/fifo_rdwr.fifo"

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s: %s\n", what, strerror(errno));
	failures++;
}

int
main(void)
{
	char buf[8];
	pid_t pid;
	int fd, status;

	/* An open that waits for ever is a failure: SIGALRM ends the test. */
	alarm(20);

	unlink(FIFO);
	if (mkfifo(FIFO, 0600) != 0) {
		perror("mkfifo");
		return 2;
	}

	/* 1. The O_RDWR open does not need an other process. */
	if ((fd = open(FIFO, O_RDWR)) < 0) {
		fail("open O_RDWR");
		return 1;
	}

	/* 2. The file is the reader of its own writes. */
	if (write(fd, "abc", 3) != 3)
		fail("write");
	else if (read(fd, buf, sizeof(buf)) != 3 || memcmp(buf, "abc", 3))
		fail("read of the data that the same file wrote");

	/* 3. The pipe is empty but a writer is open: no end of file. */
	fcntl(fd, F_SETFL, O_NONBLOCK);
	errno = 0;
	if (read(fd, buf, sizeof(buf)) != -1 || errno != EAGAIN) {
		errno = EINVAL;
		fail("non-blocking read of the empty pipe must give EAGAIN");
	}
	close(fd);

	/* 4. An open for read that waits continues at the O_RDWR open. */
	if ((pid = fork()) == 0) {
		alarm(10);
		_exit(open(FIFO, O_RDONLY) < 0 ? 1 : 0);
	}
	sleep(1);
	if ((fd = open(FIFO, O_RDWR)) < 0)
		fail("second open O_RDWR");
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		errno = EINVAL;
		fail("the waiting O_RDONLY open did not continue");
	}
	close(fd);

	unlink(FIFO);
	if (failures == 0)
		printf("ok\n");
	return failures != 0;
}
