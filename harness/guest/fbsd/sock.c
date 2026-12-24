/*
 * sock: sockets of a FreeBSD program (docs/freebsd-compat.md, group 2).
 * It checks socketpair(2) with data both ways; a descriptor sent with
 * SCM_RIGHTS in sendmsg(2) and received with recvmsg(2); sendmsg with more
 * than one iovec; a UNIX socket with bind, listen, connect, accept4 and
 * getpeername; TCP and UDP on the loopback address with getsockname and
 * recvfrom of the address; SO_RCVTIMEO; and MSG_NOSIGNAL to a closed peer
 * (EPIPE without SIGPIPE).
 *
 * Root cause that it shows if it fails: the socket calls of the shim and
 * the values that differ between FreeBSD and MINIX (sys_sock.c of
 * minix/compat/fbsdshim).
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int fail;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf(" (errno %d)\n", errno);				\
		fail = 1;						\
	}								\
} while (0)

static void
pair(void)
{
	int sv[2], fds[2], got = -1;
	char buf[64], cbuf[CMSG_SPACE(sizeof(int))];
	struct msghdr msg;
	struct iovec iov[3];
	struct cmsghdr *cm;

	CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0,
	    "socketpair");
	CHECK(fcntl(sv[0], F_GETFD) == FD_CLOEXEC, "SOCK_CLOEXEC");
	CHECK(write(sv[0], "ping", 4) == 4, "write");
	CHECK(read(sv[1], buf, sizeof(buf)) == 4 && memcmp(buf, "ping", 4) == 0,
	    "read ping");
	CHECK(write(sv[1], "pong", 4) == 4 && read(sv[0], buf, 4) == 4,
	    "pong");

	pipe(fds);
	write(fds[1], "via fd", 6);
	memset(&msg, 0, sizeof(msg));
	iov[0].iov_base = "ab";
	iov[0].iov_len = 2;
	iov[1].iov_base = "cd";
	iov[1].iov_len = 2;
	msg.msg_iov = iov;
	msg.msg_iovlen = 2;
	msg.msg_control = cbuf;
	msg.msg_controllen = sizeof(cbuf);
	cm = CMSG_FIRSTHDR(&msg);
	cm->cmsg_level = SOL_SOCKET;
	cm->cmsg_type = SCM_RIGHTS;
	cm->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(cm), &fds[0], sizeof(int));
	CHECK(sendmsg(sv[0], &msg, 0) == 4, "sendmsg");

	memset(&msg, 0, sizeof(msg));
	memset(buf, 0, sizeof(buf));
	iov[0].iov_base = buf;
	iov[0].iov_len = 1;
	iov[1].iov_base = buf + 1;
	iov[1].iov_len = 3;
	msg.msg_iov = iov;
	msg.msg_iovlen = 2;
	msg.msg_control = cbuf;
	msg.msg_controllen = sizeof(cbuf);
	CHECK(recvmsg(sv[1], &msg, MSG_CMSG_CLOEXEC) == 4 &&
	    memcmp(buf, "abcd", 4) == 0, "recvmsg data: %.4s", buf);
	cm = CMSG_FIRSTHDR(&msg);
	if (cm != NULL && cm->cmsg_type == SCM_RIGHTS)
		memcpy(&got, CMSG_DATA(cm), sizeof(int));
	CHECK(got >= 0, "SCM_RIGHTS: no descriptor");
	if (got >= 0) {
		CHECK(read(got, buf, 6) == 6 && memcmp(buf, "via fd", 6) == 0,
		    "read from the received descriptor");
		CHECK(fcntl(got, F_GETFD) == FD_CLOEXEC, "MSG_CMSG_CLOEXEC");
		close(got);
	}
	close(fds[0]);
	close(fds[1]);

	signal(SIGPIPE, SIG_DFL);
	close(sv[1]);
	CHECK(send(sv[0], "x", 1, MSG_NOSIGNAL) == -1 && errno == EPIPE,
	    "MSG_NOSIGNAL to a closed peer");
	close(sv[0]);
}

static void
unix_stream(void)
{
	struct sockaddr_un sun, peer;
	socklen_t len;
	int s, c, a;

	unlink("/tmp/fbsd_sock");
	memset(&sun, 0, sizeof(sun));
	sun.sun_family = AF_UNIX;
	strcpy(sun.sun_path, "/tmp/fbsd_sock");
	s = socket(AF_UNIX, SOCK_STREAM, 0);
	CHECK(bind(s, (struct sockaddr *) &sun, sizeof(sun)) == 0, "bind unix");
	CHECK(listen(s, 4) == 0, "listen unix");
	c = socket(AF_UNIX, SOCK_STREAM, 0);
	CHECK(connect(c, (struct sockaddr *) &sun, sizeof(sun)) == 0,
	    "connect unix");
	a = accept4(s, NULL, NULL, SOCK_NONBLOCK);
	CHECK(a >= 0, "accept4");
	CHECK((fcntl(a, F_GETFL) & O_NONBLOCK) != 0, "accept4 SOCK_NONBLOCK");
	len = sizeof(peer);
	CHECK(getpeername(c, (struct sockaddr *) &peer, &len) == 0 &&
	    peer.sun_family == AF_UNIX &&
	    strcmp(peer.sun_path, "/tmp/fbsd_sock") == 0, "getpeername unix");
	close(a);
	close(c);
	close(s);
	unlink("/tmp/fbsd_sock");
}

static void
inet(void)
{
	struct sockaddr_in sin, from;
	struct timeval tv = { 0, 200000 };
	struct timespec t0, t1;
	socklen_t len;
	char buf[16];
	int s, c, a, u1, u2;
	long ms;

	memset(&sin, 0, sizeof(sin));
	sin.sin_len = sizeof(sin);
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	s = socket(AF_INET, SOCK_STREAM, 0);
	CHECK(s >= 0, "socket tcp");
	CHECK(bind(s, (struct sockaddr *) &sin, sizeof(sin)) == 0, "bind tcp");
	len = sizeof(sin);
	CHECK(getsockname(s, (struct sockaddr *) &sin, &len) == 0 &&
	    sin.sin_family == AF_INET && sin.sin_port != 0, "getsockname tcp");
	CHECK(listen(s, 4) == 0, "listen tcp");
	c = socket(AF_INET, SOCK_STREAM, 0);
	CHECK(connect(c, (struct sockaddr *) &sin, sizeof(sin)) == 0,
	    "connect tcp");
	len = sizeof(from);
	a = accept(s, (struct sockaddr *) &from, &len);
	CHECK(a >= 0 && from.sin_family == AF_INET &&
	    from.sin_addr.s_addr == htonl(INADDR_LOOPBACK), "accept tcp");
	CHECK(write(c, "tcp", 3) == 3 && read(a, buf, 3) == 3 &&
	    memcmp(buf, "tcp", 3) == 0, "tcp data");

	CHECK(setsockopt(a, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0,
	    "SO_RCVTIMEO");
	clock_gettime(CLOCK_MONOTONIC, &t0);
	CHECK(read(a, buf, 1) == -1 && (errno == EAGAIN || errno == EWOULDBLOCK),
	    "read with SO_RCVTIMEO");
	clock_gettime(CLOCK_MONOTONIC, &t1);
	ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
	CHECK(ms >= 150 && ms < 3000, "SO_RCVTIMEO waited %ld ms", ms);
	close(a);
	close(c);
	close(s);

	u1 = socket(AF_INET, SOCK_DGRAM, 0);
	u2 = socket(AF_INET, SOCK_DGRAM, 0);
	sin.sin_port = 0;
	CHECK(bind(u1, (struct sockaddr *) &sin, sizeof(sin)) == 0, "bind udp");
	len = sizeof(sin);
	getsockname(u1, (struct sockaddr *) &sin, &len);
	CHECK(sendto(u2, "udp", 3, 0, (struct sockaddr *) &sin, sizeof(sin)) == 3,
	    "sendto");
	len = sizeof(from);
	memset(&from, 0, sizeof(from));
	CHECK(recvfrom(u1, buf, sizeof(buf), 0, (struct sockaddr *) &from,
	    &len) == 3 && from.sin_family == AF_INET && from.sin_port != 0,
	    "recvfrom");
	close(u1);
	close(u2);
}

int
main(int argc, char **argv)
{
	(void) argc;
	alarm(60);
	pair();
	unix_stream();
	inet();
	printf("%s: %s\n", argv[0], fail ? "FAIL" : "PASS");
	return fail;
}
