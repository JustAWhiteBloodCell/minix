/*
 * Check that lwIP takes the buffers of a TCP receive queue from the memory
 * pool of the LWIP service.
 *
 * Root cause: lwIP 2.2 has MEM_CUSTOM_ALLOCATOR and MEM_CUSTOM_MALLOC in
 * place of the mem_clib_malloc() definitions of lwIP 2.0.  lwipopts.h still
 * had the old names, thus lwIP 2.2 took its memory from malloc() of libc.
 * The memory pool then had no limit, and the accounting of the TCP receive
 * queues (the assertion tcpsock_recvbufs < mempool_cur_buffers() in
 * tcpsock_event_recv()) failed: a loopback connection whose receiver did
 * not read held more buffers than the pool had, and the LWIP service
 * stopped (MINIX test 80).
 *
 * The check: the sender writes to a loopback TCP connection until the
 * connection is full (EAGAIN), while the receiver does not read.  The
 * memory pool must then have more large buffers in use than one slab
 * (minix.lwip.mempool.large_used and slab_bufs; with malloc() it has
 * none).  The connection must stay up: the receiver then reads all data,
 * and a new connection works.  The check does no sysctl after a failed
 * write: a sysctl to a stopped LWIP service does not return.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
fail(const char *what)
{

	printf("FAIL: %s (errno %d)\n", what, errno);
	failures++;
}

static int
mempool_value(const char *name)
{
	char full[64];
	int value;
	size_t len;

	snprintf(full, sizeof(full), "minix.lwip.mempool.%s", name);
	len = sizeof(value);
	if (sysctlbyname(full, &value, &len, NULL, 0) != 0)
		return -1;
	return value;
}

/*
 * Make a loopback TCP connection.  Return the listening socket in 'lsd', the
 * client socket in 'csd' and the accepted socket in 'asd'.  Return 0 on
 * success.
 */
static int
make_connection(int *lsd, int *csd, int *asd)
{
	struct sockaddr_in sin;
	socklen_t len;

	if ((*lsd = socket(AF_INET, SOCK_STREAM, 0)) < 0)
		return -1;
	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(*lsd, (struct sockaddr *)&sin, sizeof(sin)) != 0 ||
	    listen(*lsd, 1) != 0)
		return -1;
	len = sizeof(sin);
	if (getsockname(*lsd, (struct sockaddr *)&sin, &len) != 0)
		return -1;
	if ((*csd = socket(AF_INET, SOCK_STREAM, 0)) < 0 ||
	    connect(*csd, (struct sockaddr *)&sin, sizeof(sin)) != 0)
		return -1;
	if ((*asd = accept(*lsd, NULL, NULL)) < 0)
		return -1;
	return 0;
}

int
main(void)
{
	static char buf[65536];
	int lsd, csd, asd, slab, used;
	ssize_t r;
	size_t sent, got;

	alarm(120);

	if (make_connection(&lsd, &csd, &asd) != 0) {
		fail("make a loopback TCP connection");
		return 1;
	}
	slab = mempool_value("slab_bufs");

	/* Fill the connection: the receiver does not read. */
	if (fcntl(csd, F_SETFL, fcntl(csd, F_GETFL) | O_NONBLOCK) != 0)
		fail("make the client socket nonblocking");
	sent = 0;
	for (;;) {
		r = write(csd, buf, sizeof(buf));
		if (r > 0) {
			sent += r;
			continue;
		}
		if (r < 0 && errno == EAGAIN) {
			/* Let the loopback interface deliver the data. */
			usleep(200000);
			r = write(csd, buf, sizeof(buf));
			if (r > 0) {
				sent += r;
				continue;
			}
			if (r < 0 && errno == EAGAIN)
				break;
		}
		fail("write to the full connection gives EAGAIN");
		break;
	}
	if (failures != 0)
		return 1;	/* the LWIP service may be gone: no sysctl */

	/* The receive queue holds the data: it uses more than one slab. */
	used = mempool_value("large_used");
	printf("sent %zu bytes; large buffers in use %d; slab %d\n",
	    sent, used, slab);
	if (slab <= 0 || used <= slab)
		fail("the receive queue uses more large buffers than one slab");

	/* The receiver reads all data. */
	got = 0;
	while (got < sent) {
		r = read(asd, buf, sizeof(buf));
		if (r <= 0) {
			fail("read all data from the full connection");
			break;
		}
		got += r;
	}
	close(csd);
	close(asd);
	close(lsd);

	/* The LWIP service still works. */
	if (make_connection(&lsd, &csd, &asd) != 0)
		fail("make a new loopback TCP connection");
	else if (write(csd, "x", 1) != 1 || read(asd, buf, 1) != 1)
		fail("send a byte over the new connection");

	return failures != 0;
}
