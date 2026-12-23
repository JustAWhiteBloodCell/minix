/*
 * Two threads that look up a name with getaddrinfo(3) at the same time
 * use two different resolver states, thus two different sockets.
 *
 * Root cause of the check: libc gets its resolver state from
 * __res_get_state(). libc gave a weak definition that returns the one
 * global state _nres, and libpthread gave a strong definition with a
 * state for each lookup. A static program takes libpthread.a before
 * libc.a, and the linker does not take an object from libpthread.a for
 * a symbol that libc.a uses but that no earlier object needs. Thus all
 * the threads of a static program used _nres and its socket. curl,
 * which is static and looks up the A and the AAAA records in two
 * threads, then read the answer of the other thread, ignored it, and
 * waited for the time limit of the resolver ("Could not resolve host").
 *
 * The program goes into a chroot directory with its own resolv.conf,
 * and is the name server on 127.0.0.1 itself. The server answers only
 * when it has the two queries, so that the two lookups always overlap.
 * It records the source port of each query: two lookups through one
 * state send from one socket, thus from one port.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netdb.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NAME		"host.test."
#define QUERIES		2

static int failures;
static int server_ready[2];

struct query {
	unsigned char buf[512];
	ssize_t len;
	struct sockaddr_in from;
};

struct lookup {
	int family;
	int error;
};

static void
fail(const char *what)
{
	printf("FAIL: %s\n", what);
	failures++;
}

/* Make a chroot directory whose resolv.conf names 127.0.0.1. */
static void
enter_root(void)
{
	char dir[] = "/tmp/res_threads.XXXXXX";
	char path[64];
	FILE *f;

	if (mkdtemp(dir) == NULL) {
		perror("mkdtemp");
		exit(2);
	}
	snprintf(path, sizeof(path), "%s/etc", dir);
	if (mkdir(path, 0755) == -1) {
		perror("mkdir");
		exit(2);
	}
	snprintf(path, sizeof(path), "%s/etc/resolv.conf", dir);
	if ((f = fopen(path, "w")) == NULL) {
		perror("resolv.conf");
		exit(2);
	}
	fprintf(f, "nameserver 127.0.0.1\noptions timeout:3 attempts:1\n");
	fclose(f);
	if (chroot(dir) == -1 || chdir("/") == -1) {
		perror("chroot");
		exit(2);
	}
}

/* Make the answer to a query for an A or an AAAA record in place. */
static void
answer(struct query *q)
{
	static const unsigned char a[4] = { 192, 0, 2, 1 };
	static const unsigned char aaaa[16] = { 0x20, 0x01, 0x0d, 0xb8,
	    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
	unsigned char *p = q->buf + q->len;
	unsigned char type_hi = q->buf[q->len - 4];
	unsigned char type_lo = q->buf[q->len - 3];
	int is_aaaa = (type_hi == 0 && type_lo == 28);

	q->buf[2] = 0x81;			/* QR, RD */
	q->buf[3] = 0x80;			/* RA, no error */
	q->buf[6] = 0; q->buf[7] = 1;		/* one answer */
	q->buf[8] = q->buf[9] = 0;
	q->buf[10] = q->buf[11] = 0;		/* no additional records */
	*p++ = 0xc0; *p++ = 12;			/* the name of the question */
	*p++ = type_hi; *p++ = type_lo;
	*p++ = 0; *p++ = 1;			/* class IN */
	*p++ = 0; *p++ = 0; *p++ = 0; *p++ = 60;
	*p++ = 0; *p++ = is_aaaa ? 16 : 4;
	memcpy(p, is_aaaa ? aaaa : a, is_aaaa ? 16 : 4);
	p += is_aaaa ? 16 : 4;
	q->len = p - q->buf;
}

static void *
server(void *arg)
{
	static struct query q[QUERIES];
	struct sockaddr_in sin;
	struct timeval tv = { 5, 0 };
	socklen_t len;
	int i, n, s;

	(void)arg;
	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_port = htons(53);
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if ((s = socket(AF_INET, SOCK_DGRAM, 0)) == -1 ||
	    bind(s, (struct sockaddr *)&sin, sizeof(sin)) == -1 ||
	    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == -1) {
		perror("server socket");
		exit(2);
	}
	write(server_ready[1], "r", 1);

	/* Answer only when both lookups wait for an answer. */
	for (n = 0; n < QUERIES; n++) {
		len = sizeof(q[n].from);
		q[n].len = recvfrom(s, q[n].buf, sizeof(q[n].buf) - 32, 0,
		    (struct sockaddr *)&q[n].from, &len);
		if (q[n].len < 12 + 5) {
			fail("the server did not get two queries");
			break;
		}
	}
	if (n == QUERIES && q[0].from.sin_port == q[1].from.sin_port) {
		printf("FAIL: the two lookups sent their queries from one "
		    "socket (port %u): the threads use one resolver state\n",
		    ntohs(q[0].from.sin_port));
		failures++;
	}
	for (i = 0; i < n; i++) {
		answer(&q[i]);
		sendto(s, q[i].buf, q[i].len, 0,
		    (struct sockaddr *)&q[i].from, sizeof(q[i].from));
	}
	close(s);
	return NULL;
}

static void *
lookup(void *arg)
{
	struct lookup *l = arg;
	struct addrinfo hints, *res;

	memset(&hints, 0, sizeof(hints));
	hints.ai_family = l->family;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_flags = AI_NUMERICSERV;
	l->error = getaddrinfo(NAME, "80", &hints, &res);
	if (l->error == 0)
		freeaddrinfo(res);
	return NULL;
}

int
main(void)
{
	struct lookup l[QUERIES] = { { AF_INET, 0 }, { AF_INET6, 0 } };
	pthread_t st, lt[QUERIES];
	char c;
	int i;

	alarm(30);
	enter_root();
	if (pipe(server_ready) == -1 ||
	    pthread_create(&st, NULL, server, NULL) != 0 ||
	    read(server_ready[0], &c, 1) != 1) {
		perror("server");
		return 2;
	}
	for (i = 0; i < QUERIES; i++)
		pthread_create(&lt[i], NULL, lookup, &l[i]);
	for (i = 0; i < QUERIES; i++)
		pthread_join(lt[i], NULL);
	pthread_join(st, NULL);

	for (i = 0; i < QUERIES; i++) {
		if (l[i].error != 0) {
			printf("FAIL: the %s lookup failed: %s\n",
			    l[i].family == AF_INET ? "A" : "AAAA",
			    gai_strerror(l[i].error));
			failures++;
		}
	}
	return failures != 0;
}
