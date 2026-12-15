/*
 * Check the DNS resolver of libc (res_send). It waits for the answer with
 * poll(2). A child process answers queries on 127.0.0.1: the first query
 * gets an A record, the second gets no answer, so the resolver must time
 * out.
 */
#include <sys/socket.h>
#include <sys/wait.h>

#include <netinet/in.h>
#include <arpa/inet.h>
#include <arpa/nameser.h>
#include <resolv.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PORT	5353

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

/* Answer the first query with 10.1.2.3, and ignore the queries after it. */
static void server(int s)
{
	unsigned char buf[512];
	static const unsigned char answer[] = {
		0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 10, 1, 2, 3
	};
	struct sockaddr_in from;
	socklen_t fromlen;
	ssize_t n;

	fromlen = sizeof(from);
	n = recvfrom(s, buf, sizeof(buf), 0, (struct sockaddr *)&from,
	    &fromlen);
	if (n < 12 || n + sizeof(answer) > sizeof(buf))
		_exit(1);
	buf[2] = 0x81;			/* response, recursion desired */
	buf[3] = 0x80;			/* recursion available, no error */
	buf[6] = 0;			/* one answer */
	buf[7] = 1;
	memcpy(buf + n, answer, sizeof(answer));
	sendto(s, buf, n + sizeof(answer), 0, (struct sockaddr *)&from,
	    fromlen);
	for (;;)
		recvfrom(s, buf, sizeof(buf), 0, NULL, NULL);
}

int
main(void)
{
	struct sockaddr_in sin;
	unsigned char ans[512];
	struct timespec t0, t1;
	pid_t pid;
	int s, n;

	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_port = htons(PORT);
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s < 0 || bind(s, (struct sockaddr *)&sin, sizeof(sin)) != 0) {
		perror("bind");
		return 1;
	}
	if ((pid = fork()) == 0)
		server(s);
	close(s);

	res_init();
	_res.nscount = 1;
	_res.nsaddr_list[0] = sin;
	_res.retrans = 1;
	_res.retry = 1;
	_res.options &= ~RES_DNSRCH;

	n = res_query("host.test", C_IN, T_A, ans, sizeof(ans));
	check("res_query gets the answer of the server",
	    n > 0 && memcmp(ans + n - 4, "\x0a\x01\x02\x03", 4) == 0);

	clock_gettime(CLOCK_MONOTONIC, &t0);
	n = res_query("other.test", C_IN, T_A, ans, sizeof(ans));
	clock_gettime(CLOCK_MONOTONIC, &t1);
	check("res_query times out when the server does not answer",
	    n < 0 && t1.tv_sec - t0.tv_sec < 10);

	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
	return failures != 0;
}
