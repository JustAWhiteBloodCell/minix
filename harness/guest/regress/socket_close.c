/*
 * Check that close(2) of a socket ends before the next call of the process.
 * VFS sends the close request to the socket driver and suspends the process.
 * The worker thread of the close then can block, for example to release the
 * vnode. If the reply of the socket driver arrives in that time, VFS must not
 * resume the process before the worker thread ends. Else, on SMP, the process
 * sends its next call while VFS still does the close, and VFS panics with
 * "process has two calls".
 */
#include <sys/socket.h>

#include <stdio.h>
#include <unistd.h>

#define COUNT	20000

int
main(void)
{
	int i, fd;

	for (i = 0; i < COUNT; i++) {
		if ((fd = socket(AF_UNIX, SOCK_STREAM, 0)) == -1) {
			perror("socket");
			return 1;
		}
		if (close(fd) != 0) {
			perror("close");
			return 1;
		}
	}
	printf("PASS  close(2) of a socket ends before the next call\n");
	return 0;
}
