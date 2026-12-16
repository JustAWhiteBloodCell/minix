/*
 * Check that recv(2) of zero bytes on an empty UNIX domain stream socket
 * gives zero. UDS ends such a call without data. It must not read the
 * receive buffer: when the buffer is empty, the buffer still has the header
 * of the last segment, and a read of that header gives a segment that is not
 * there. Then UDS stops on an assertion.
 */
#include <sys/socket.h>

#include <stdio.h>
#include <unistd.h>

int
main(void)
{
	char buf[16];
	ssize_t r;
	int fd[2];

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd) != 0) {
		perror("socketpair");
		return 1;
	}
	/* Leave the header of a segment in the receive buffer. */
	if (send(fd[0], "0123456789", 10, 0) != 10 ||
	    recv(fd[1], buf, sizeof(buf), 0) != 10) {
		perror("send or recv");
		return 1;
	}
	r = recv(fd[1], buf, 0, MSG_DONTWAIT);
	printf("%s  recv of zero bytes on an empty stream socket gives zero "
	    "(%zd)\n", r == 0 ? "PASS" : "FAIL", r);
	return r != 0;
}
