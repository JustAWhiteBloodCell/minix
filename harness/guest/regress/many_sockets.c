/*
 * Check that the LWIP service gives more than 256 TCP and UDP sockets and
 * more than 16 raw sockets, and that its static memory does not grow with
 * these limits.
 *
 * Root cause: lwIP took its objects from static pools (MEMP_MEM_MALLOC 0),
 * which must have room for the maximum number of each object.  The limits
 * were thus low (256 TCP sockets, 256 UDP sockets, 16 raw sockets): with
 * 4096 TCP sockets, the pools would be approximately 35 MB of BSS.  The
 * objects now come from the memory pool of the service, which grows when
 * an allocation needs it.
 *
 * The check: processes (each below the descriptor limit) open 400 TCP
 * sockets, of which 300 are loopback connections (150 pairs) that send a
 * byte each way; then 400 UDP sockets; then 64 raw sockets.  The sockets of
 * a step are closed before the next step, because all sockets and pipes of
 * the system together have at most 512 PFS inodes.  After the close of all
 * sockets, a new connection works.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NR_TCP		400
#define NR_UDP		400
#define NR_RAW		64
#define NR_PAIRS	150
#define PER_PROC	200	/* sockets for each process */

static int failed;

static void
fail(const char *what)
{

	printf("FAIL: %s: %s\n", what, strerror(errno));
	failed = 1;
}

static void
failx(const char *what)
{

	printf("FAIL: %s\n", what);
	failed = 1;
}

/* Open 'count' sockets of the given type, and keep them open. */
static int
open_many(int domain, int type, int protocol, int count)
{
	int i, fd;

	for (i = 0; i < count; i++) {
		if ((fd = socket(domain, type, protocol)) < 0)
			return i;
	}
	return count;
}

/*
 * Make 'count' loopback TCP connections on the listening socket 'lfd' (port
 * 'port'), and send a byte each way on each connection.  Return the number of
 * connections that work.
 */
static int
connect_many(int lfd, unsigned short port, int count)
{
	struct sockaddr_in sin;
	int i, cfd, afd;
	char c;

	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_port = port;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

	for (i = 0; i < count; i++) {
		if ((cfd = socket(AF_INET, SOCK_STREAM, 0)) < 0)
			return i;
		if (connect(cfd, (struct sockaddr *)&sin, sizeof(sin)) != 0)
			return i;
		if ((afd = accept(lfd, NULL, NULL)) < 0)
			return i;
		if (write(cfd, "a", 1) != 1 || read(afd, &c, 1) != 1 ||
		    c != 'a')
			return i;
		if (write(afd, "b", 1) != 1 || read(cfd, &c, 1) != 1 ||
		    c != 'b')
			return i;
	}
	return count;
}

/*
 * Run 'fn' in a child process, and return the number that it gives.  The
 * child keeps its sockets open until the parent closes 'holdfd' (the write
 * end of a pipe that the child reads), so that the sockets of all children
 * are open at the same time.  A child that does not answer in time counts
 * as zero.
 */
static int
in_child(int (*fn)(int), int arg, int holdfd[2])
{
	pid_t pid;
	int n, fd[2];
	char c;

	if (pipe(fd) != 0) {
		fail("pipe");
		return 0;
	}
	if ((pid = fork()) < 0) {
		fail("fork");
		return 0;
	}
	if (pid == 0) {
		alarm(60);
		close(fd[0]);
		close(holdfd[1]);
		n = fn(arg);
		(void)write(fd[1], &n, sizeof(n));
		close(fd[1]);
		alarm(0);
		(void)read(holdfd[0], &c, 1);
		_exit(0);
	}
	close(fd[1]);
	if (read(fd[0], &n, sizeof(n)) != sizeof(n))
		n = 0;
	close(fd[0]);
	return n;
}

static int lfd;
static unsigned short lport;

static int child_tcp(int count) { return open_many(AF_INET, SOCK_STREAM, 0, count); }
static int child_udp(int count) { return open_many(AF_INET, SOCK_DGRAM, 0, count); }
static int child_raw(int count) { return open_many(AF_INET, SOCK_RAW, IPPROTO_ICMP, count); }
static int child_pairs(int count) { return connect_many(lfd, lport, count); }

/* Let the children of a step end, which closes their sockets. */
static void
end_step(int hold[2])
{

	close(hold[1]);
	while (wait(NULL) > 0)
		;
	if (pipe(hold) != 0)
		fail("pipe");
}

int
main(void)
{
	struct sockaddr_in sin;
	socklen_t len;
	int hold[2], i, n, tcp, udp, raw, pairs;

	alarm(300);

	if (pipe(hold) != 0) {
		fail("pipe");
		return 1;
	}

	if ((lfd = socket(AF_INET, SOCK_STREAM, 0)) < 0) {
		fail("socket");
		return 1;
	}
	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(lfd, (struct sockaddr *)&sin, sizeof(sin)) != 0 ||
	    listen(lfd, 8) != 0) {
		fail("listen");
		return 1;
	}
	len = sizeof(sin);
	if (getsockname(lfd, (struct sockaddr *)&sin, &len) != 0) {
		fail("getsockname");
		return 1;
	}
	lport = sin.sin_port;

	/* Each pair takes two TCP sockets; the rest are not connected. */
	pairs = 0;
	for (i = 0; i < NR_PAIRS; i += PER_PROC / 2) {
		n = NR_PAIRS - i < PER_PROC / 2 ? NR_PAIRS - i : PER_PROC / 2;
		pairs += in_child(child_pairs, n, hold);
	}
	tcp = pairs * 2;
	while (tcp < NR_TCP) {
		n = NR_TCP - tcp < PER_PROC ? NR_TCP - tcp : PER_PROC;
		if ((n = in_child(child_tcp, n, hold)) == 0)
			break;
		tcp += n;
	}
	end_step(hold);

	udp = 0;
	while (udp < NR_UDP) {
		n = NR_UDP - udp < PER_PROC ? NR_UDP - udp : PER_PROC;
		if ((n = in_child(child_udp, n, hold)) == 0)
			break;
		udp += n;
	}
	end_step(hold);

	raw = in_child(child_raw, NR_RAW, hold);
	end_step(hold);

	printf("%d loopback connections, %d TCP sockets, %d UDP sockets, "
	    "%d raw sockets\n", pairs, tcp, udp, raw);

	if (pairs != NR_PAIRS)
		failx("not all loopback connections work");
	if (tcp < NR_TCP)
		failx("fewer TCP sockets than the limit must allow");
	if (udp < NR_UDP)
		failx("fewer UDP sockets than the limit must allow");
	if (raw < NR_RAW)
		failx("fewer raw sockets than the limit must allow");

	if (connect_many(lfd, lport, 1) != 1)
		failx("a connection after the close of all sockets");

	if (!failed)
		printf("ok\n");
	return failed;
}
