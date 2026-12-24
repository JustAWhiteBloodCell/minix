/*
 * socketpair(2) of AF_UNIX datagram sockets.
 *
 * Each socket of the pair sends to the other socket with send(2), without
 * an address, and each datagram arrives whole. A third socket cannot send
 * to a socket of the pair. When one socket closes, a send of the other
 * socket fails.
 *
 * Root cause: the UDS service refused SOCK_DGRAM in its pair function
 * (EOPNOTSUPP). It links the two sockets as connect(2) does for datagram
 * sockets: each socket is on the queue of the other socket.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d)\n", what, errno);
	failures++;
}

int
main(void)
{
	struct sockaddr_un sun;
	char buf[64];
	int sv[2], s, type;
	ssize_t n;

	alarm(20);
	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) != 0) {
		fail("socketpair of SOCK_DGRAM");
		return 1;
	}
	if (send(sv[0], "abc", 3, 0) != 3 || send(sv[0], "de", 2, 0) != 2)
		fail("send from the first socket");
	n = recv(sv[1], buf, sizeof(buf), 0);
	if (n != 3 || memcmp(buf, "abc", 3) != 0)
		fail("first datagram");
	n = recv(sv[1], buf, sizeof(buf), 0);
	if (n != 2 || memcmp(buf, "de", 2) != 0)
		fail("second datagram");
	if (send(sv[1], "xyz", 3, 0) != 3)
		fail("send from the second socket");
	n = recv(sv[0], buf, sizeof(buf), MSG_DONTWAIT);
	if (n != 3 || memcmp(buf, "xyz", 3) != 0)
		fail("datagram to the first socket");
	type = 0;
	{
		socklen_t len = sizeof(type);

		if (getsockopt(sv[0], SOL_SOCKET, SO_TYPE, &type, &len) != 0 ||
		    type != SOCK_DGRAM)
			fail("SO_TYPE of a socket of the pair");
	}

	/* A third socket cannot send to a linked socket of the pair. */
	memset(&sun, 0, sizeof(sun));
	sun.sun_family = AF_UNIX;
	strlcpy(sun.sun_path, "/tmp/socketpair_dgram.sock", sizeof(sun.sun_path));
	unlink(sun.sun_path);
	if ((s = socket(AF_UNIX, SOCK_DGRAM, 0)) < 0 ||
	    bind(s, (struct sockaddr *) &sun, sizeof(sun)) != 0)
		fail("socket and bind of a third socket");
	if (connect(sv[0], (struct sockaddr *) &sun, sizeof(sun)) != 0)
		fail("connect of a socket of the pair to a different socket");
	if (send(sv[0], "q", 1, 0) != 1 || recv(s, buf, sizeof(buf),
	    MSG_DONTWAIT) != 1)
		fail("send after connect to a different socket");
	close(s);
	unlink(sun.sun_path);

	/* When the peer closes, a send fails. */
	close(sv[0]);
	if (send(sv[1], "z", 1, 0) != -1)
		fail("send to a closed peer succeeds");
	close(sv[1]);

	if (failures == 0)
		printf("ok\n");
	return failures != 0;
}
