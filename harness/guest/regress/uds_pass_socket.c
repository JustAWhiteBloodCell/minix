/*
 * uds_pass_socket: a UNIX socket can go to a different process in
 * SCM_RIGHTS over a UNIX socket, as Casper of FreeBSD and D-Bus do.
 *
 * It checks:
 * 1. sendmsg() of a UNIX socket descriptor over a UNIX socket succeeds,
 *    and the receiver can use the socket that it gets.
 * 2. A UNIX socket that is in flight and that has no other reference
 *    closes when the receiving socket closes, and UDS continues to
 *    operate. A child process does this step, with a time limit.
 *
 * Root cause: VFS refused copyfd(COPYFD_FROM) with EDEADLK when UDS copied
 * in a socket of UDS, because the close of the last reference to that
 * socket by UDS (closenb) made VFS send SDEV_CLOSE to UDS and wait for the
 * reply, while UDS waited for VFS. VFS now sends that close without a
 * wait when the socket driver closes a socket of its own.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/wait.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int fail;

#define FAIL(...) do {							\
	printf("FAIL: " __VA_ARGS__);					\
	printf(" (errno %d)\n", errno);					\
	fail = 1;							\
} while (0)

static int
send_fd(int s, int fd)
{
	char cbuf[CMSG_SPACE(sizeof(int))];
	struct msghdr msg;
	struct iovec iov;
	struct cmsghdr *cm;

	memset(&msg, 0, sizeof(msg));
	memset(cbuf, 0, sizeof(cbuf));
	iov.iov_base = "F";
	iov.iov_len = 1;
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = cbuf;
	msg.msg_controllen = sizeof(cbuf);
	cm = CMSG_FIRSTHDR(&msg);
	cm->cmsg_level = SOL_SOCKET;
	cm->cmsg_type = SCM_RIGHTS;
	cm->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(cm), &fd, sizeof(int));
	return sendmsg(s, &msg, 0) == 1 ? 0 : -1;
}

static int
recv_fd(int s)
{
	char cbuf[CMSG_SPACE(sizeof(int))], c;
	struct msghdr msg;
	struct iovec iov;
	struct cmsghdr *cm;
	int fd = -1;

	memset(&msg, 0, sizeof(msg));
	iov.iov_base = &c;
	iov.iov_len = 1;
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = cbuf;
	msg.msg_controllen = sizeof(cbuf);
	if (recvmsg(s, &msg, 0) != 1)
		return -1;
	cm = CMSG_FIRSTHDR(&msg);
	if (cm != NULL && cm->cmsg_type == SCM_RIGHTS)
		memcpy(&fd, CMSG_DATA(cm), sizeof(int));
	return fd;
}

static void
pass_and_use(void)
{
	int a[2], b[2], got;
	char buf[8];

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, a) != 0 ||
	    socketpair(AF_UNIX, SOCK_STREAM, 0, b) != 0) {
		FAIL("socketpair");
		return;
	}
	if (send_fd(a[0], b[0]) != 0) {
		FAIL("sendmsg of a UNIX socket in SCM_RIGHTS");
		return;
	}
	close(b[0]);
	if ((got = recv_fd(a[1])) < 0) {
		FAIL("recvmsg: no descriptor");
		return;
	}
	if (write(got, "hello", 5) != 5 || read(b[1], buf, 5) != 5 ||
	    memcmp(buf, "hello", 5) != 0)
		FAIL("data through the received socket");
	if (write(b[1], "back", 4) != 4 || read(got, buf, 4) != 4 ||
	    memcmp(buf, "back", 4) != 0)
		FAIL("data back to the received socket");
	close(got);
	close(b[1]);
	close(a[0]);
	close(a[1]);
}

/* The child: put the only reference to a socket in flight, then close the
 * receiver without a receive. UDS closes the socket that is in flight.
 */
static int
close_in_flight(void)
{
	int a[2], b[2], c[2];
	char buf[4];

	alarm(10);
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, a) != 0 ||
	    socketpair(AF_UNIX, SOCK_STREAM, 0, b) != 0)
		return 2;
	if (send_fd(a[0], b[0]) != 0)
		return 3;
	close(b[0]);
	close(a[1]);
	close(a[0]);
	/* The peer of the socket that was in flight sees the end. */
	if (read(b[1], buf, sizeof(buf)) != 0)
		return 4;
	/* UDS continues to operate. */
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, c) != 0 ||
	    write(c[0], "x", 1) != 1 || read(c[1], buf, 1) != 1)
		return 5;
	return 0;
}

int
main(void)
{
	int status;
	pid_t pid;

	alarm(30);
	pass_and_use();

	if ((pid = fork()) == 0)
		_exit(close_in_flight());
	if (waitpid(pid, &status, 0) != pid)
		FAIL("waitpid");
	else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		FAIL("close of a socket in flight: status 0x%x", status);

	printf("uds_pass_socket: %s\n", fail ? "FAIL" : "PASS");
	return fail;
}
