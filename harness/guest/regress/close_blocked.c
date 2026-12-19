/*
 * A thread closes a socket while a different thread of the same process
 * waits in a call on the socket. The call must end with EBADF, and the
 * network service must continue to operate. curl does this when its
 * resolver thread waits for a DNS answer and the main thread stops.
 *
 * Root cause of the check: libsockevent did not expect a close request
 * for a socket with suspended calls. Before kernel threads, only one
 * call of a process could use a socket. The network service (lwip)
 * stopped on the assertion "sock->sock_proc == NULL" in sockevent_close.
 * The fix: libsockevent ends the suspended calls with EBADF, as NetBSD
 * does.
 *
 * The check does this for a receive on a UDP socket and for an accept on
 * a TCP socket. Then it sends a datagram on the loopback interface to
 * make sure that the network service operates.
 */
#include <sys/socket.h>

#include <netinet/in.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;
static int sock;
static int call_errno;
static int call_result;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d: %s)\n", what, errno, strerror(errno));
	failures++;
}

static void *
recv_thread(void *arg)
{
	char buf[16];

	call_result = (int)recv(sock, buf, sizeof(buf), 0);
	call_errno = errno;
	return arg;
}

static void *
accept_thread(void *arg)
{
	call_result = accept(sock, NULL, NULL);
	call_errno = errno;
	return arg;
}

static int
bound_socket(int type)
{
	struct sockaddr_in sin;
	int fd;

	if ((fd = socket(AF_INET, type, 0)) < 0) {
		fail("socket");
		return -1;
	}
	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(fd, (struct sockaddr *)&sin, sizeof(sin)) < 0)
		fail("bind");
	return fd;
}

/* Start 'fn' in a thread, close the socket, and examine the result. */
static void
close_while_blocked(const char *what, void *(*fn)(void *))
{
	pthread_t thread;

	call_result = 0;
	call_errno = 0;
	if (pthread_create(&thread, NULL, fn, NULL) != 0) {
		fail("pthread_create");
		return;
	}
	/* Give the thread time to start its call and to wait. */
	usleep(300000);
	if (close(sock) != 0)
		fail("close");
	if (pthread_join(thread, NULL) != 0)
		fail("pthread_join");
	if (call_result != -1 || call_errno != EBADF) {
		printf("FAIL: %s after close: result %d, errno %d (expected "
		    "-1, EBADF)\n", what, call_result, call_errno);
		failures++;
	}
}

/* Send a datagram to a socket on the loopback interface. */
static void
check_loopback(void)
{
	struct sockaddr_in sin;
	socklen_t len = sizeof(sin);
	char buf[4];
	int fd;

	if ((fd = bound_socket(SOCK_DGRAM)) < 0)
		return;
	if (getsockname(fd, (struct sockaddr *)&sin, &len) < 0)
		fail("getsockname");
	if (sendto(fd, "ok", 2, 0, (struct sockaddr *)&sin, sizeof(sin)) != 2)
		fail("sendto on the loopback interface");
	if (recv(fd, buf, sizeof(buf), 0) != 2)
		fail("recv on the loopback interface");
	close(fd);
}

int
main(void)
{
	/* If the network service stops, the calls do not return. */
	alarm(30);

	if ((sock = bound_socket(SOCK_DGRAM)) >= 0)
		close_while_blocked("recv on a UDP socket", recv_thread);

	if ((sock = bound_socket(SOCK_STREAM)) >= 0) {
		if (listen(sock, 1) < 0)
			fail("listen");
		close_while_blocked("accept on a TCP socket", accept_thread);
	}

	check_loopback();

	return failures != 0;
}
