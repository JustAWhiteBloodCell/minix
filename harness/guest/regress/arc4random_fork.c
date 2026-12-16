/*
 * Check that arc4random(3) gives other numbers in the child of fork(2) than
 * in the parent. arc4random keeps its state in the process. fork(2) must run
 * the pthread_atfork(3) handler of arc4random, which makes the child get a
 * new key. If the handler does not run, the child and the parent give the
 * same numbers.
 *
 * arc4random reseeds from /dev/urandom. If that read fails, the parent and
 * the child also give the same numbers. Thus on a failure, the test shows the
 * result of a read of /dev/urandom in the parent and in the child.
 */
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define COUNT 8

/* Read from /dev/urandom. Return 0, or the error number of the failure. */
static int
urandom_error(void)
{
	char buf[32];
	ssize_t n;
	int fd, error = 0;

	if ((fd = open("/dev/urandom", O_RDONLY)) == -1)
		return errno;
	if ((n = read(fd, buf, sizeof(buf))) == -1)
		error = errno;
	else if (n != sizeof(buf))
		error = EIO;
	close(fd);
	return error;
}

int
main(void)
{
	uint32_t parent[COUNT], child[COUNT];
	int fds[2], i, same = 1, status, error;
	pid_t pid;

	(void)arc4random();	/* make the state before the fork */
	if (pipe(fds) != 0)
		return 2;
	if ((pid = fork()) == 0) {
		for (i = 0; i < COUNT; i++)
			child[i] = arc4random();
		/* The exit status is the result of the /dev/urandom read. */
		_exit(write(fds[1], child, sizeof(child)) == sizeof(child) ?
		    urandom_error() : 255);
	}
	for (i = 0; i < COUNT; i++)
		parent[i] = arc4random();
	if (read(fds[0], child, sizeof(child)) != sizeof(child))
		return 2;
	error = urandom_error();
	waitpid(pid, &status, 0);
	for (i = 0; i < COUNT; i++)
		if (parent[i] != child[i])
			same = 0;
	printf("%s  the child of fork gets other random numbers\n",
	    same ? "FAIL" : "PASS");
	if (same) {
		printf("read of /dev/urandom in the parent: %s\n",
		    strerror(error));
		printf("read of /dev/urandom in the child: %s\n",
		    WIFEXITED(status) && WEXITSTATUS(status) != 255 ?
		    strerror(WEXITSTATUS(status)) : "no result");
	}
	return same;
}
