/*
 * Sockets in flight in SCM_RIGHTS do not take all the sockets of UDS.
 *
 * The program sends OPEN_MAX + 1 UNIX datagram sockets, each in
 * SCM_RIGHTS over itself to one bound socket, and closes each of them; the
 * bound socket does not receive. Each send must work or give EDEADLK, and
 * socket() and close() must work all the time (as in subtest 12 of test90).
 *
 * Root cause: when UDS copies in a socket of its own, the socket stays
 * open until the receiver gets it, and it uses one of the NR_UDSSOCK
 * sockets of UDS. VFS had no limit on such copies, thus after about 250
 * sends socket() gave ENOBUFS. VFS now gives EDEADLK when the socket
 * driver holds SOCK_INFLIGHT_MAX sockets of its own.
 */
#include <sys/socket.h>
#include <sys/un.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define PATH	"/tmp/uds_inflight.sock"

static int
send_fd(int s, struct sockaddr_un *to, int fd)
{
	union {
		struct cmsghdr h;
		char b[CMSG_SPACE(sizeof(int))];
	} u;
	struct msghdr m;
	struct iovec v;
	struct cmsghdr *h;
	char c = 'X';

	memset(&m, 0, sizeof(m));
	memset(&u, 0, sizeof(u));
	v.iov_base = &c;
	v.iov_len = 1;
	m.msg_iov = &v;
	m.msg_iovlen = 1;
	m.msg_name = to;
	m.msg_namelen = sizeof(*to);
	m.msg_control = u.b;
	m.msg_controllen = sizeof(u.b);
	h = CMSG_FIRSTHDR(&m);
	h->cmsg_level = SOL_SOCKET;
	h->cmsg_type = SCM_RIGHTS;
	h->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(h), &fd, sizeof(fd));
	return sendmsg(s, &m, 0);
}

int
main(void)
{
	struct sockaddr_un sun;
	int i, fd, fd2, r, refused = 0;

	alarm(60);
	memset(&sun, 0, sizeof(sun));
	sun.sun_family = AF_UNIX;
	strlcpy(sun.sun_path, PATH, sizeof(sun.sun_path));
	unlink(PATH);
	if ((fd = socket(AF_UNIX, SOCK_DGRAM, 0)) < 0 ||
	    bind(fd, (struct sockaddr *) &sun, sizeof(sun)) != 0) {
		printf("FAIL: the bound socket: errno %d\n", errno);
		return 1;
	}
	for (i = 0; i < OPEN_MAX + 1; i++) {
		if ((fd2 = socket(AF_UNIX, SOCK_DGRAM, 0)) < 0) {
			printf("FAIL: socket %d: errno %d\n", i, errno);
			return 1;
		}
		if ((r = send_fd(fd2, &sun, fd2)) != 1) {
			if (r != -1 || errno != EDEADLK) {
				printf("FAIL: send %d: r %d errno %d\n", i, r,
				    errno);
				return 1;
			}
			refused++;
		}
		if (close(fd2) != 0) {
			printf("FAIL: close %d: errno %d\n", i, errno);
			return 1;
		}
	}
	if (refused == 0)
		printf("FAIL: no send gave EDEADLK\n");
	close(fd);
	unlink(PATH);
	if (refused == 0)
		return 1;
	printf("ok (%d sends refused)\n", refused);
	return 0;
}
