/*
 * tcpbench: measure the TCP throughput of the system.
 *
 *   tcpbench -s PORT          accept one connection, read until the end,
 *                             and write the rate
 *   tcpbench -c HOST PORT MB  connect, write MB megabytes, and write the
 *                             rate
 *   tcpbench -r PORT MB       accept one connection, write MB megabytes to
 *                             it, and write the rate
 *
 * The program has a time limit of 120 seconds (alarm), so that a stopped
 * transfer does not stop the command.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BUF_SIZE	(64 * 1024)
#define TIME_LIMIT	120

static char buf[BUF_SIZE];

static double
now(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec / 1e6;
}

static void
report(const char *what, long long bytes, double secs)
{
	printf("%s %lld bytes in %.2f s: %.1f MB/s\n", what, bytes, secs,
	    bytes / secs / 1e6);
}

static int
accept_one(int port)
{
	struct sockaddr_in sin;
	int s, c, on = 1;

	if ((s = socket(AF_INET, SOCK_STREAM, 0)) < 0)
		err(1, "socket");
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_port = htons(port);
	if (bind(s, (struct sockaddr *)&sin, sizeof(sin)) < 0)
		err(1, "bind");
	if (listen(s, 1) < 0)
		err(1, "listen");
	if ((c = accept(s, NULL, NULL)) < 0)
		err(1, "accept");
	close(s);
	return c;
}

static void
send_all(int fd, long long total)
{
	long long done = 0;
	double t0 = now();
	ssize_t n;

	while (done < total) {
		n = write(fd, buf, total - done < BUF_SIZE ?
		    (size_t)(total - done) : BUF_SIZE);
		if (n <= 0)
			err(1, "write");
		done += n;
	}
	close(fd);
	report("sent", done, now() - t0);
}

int
main(int argc, char **argv)
{
	struct sockaddr_in sin;
	long long total = 0;
	double t0;
	ssize_t n;
	int fd;

	alarm(TIME_LIMIT);

	if (argc == 3 && !strcmp(argv[1], "-s")) {
		fd = accept_one(atoi(argv[2]));
		t0 = now();
		while ((n = read(fd, buf, sizeof(buf))) > 0)
			total += n;
		report("received", total, now() - t0);
		return 0;
	}
	if (argc == 4 && !strcmp(argv[1], "-r")) {
		fd = accept_one(atoi(argv[2]));
		send_all(fd, atoll(argv[3]) * 1000000LL);
		return 0;
	}
	if (argc == 5 && !strcmp(argv[1], "-c")) {
		if ((fd = socket(AF_INET, SOCK_STREAM, 0)) < 0)
			err(1, "socket");
		memset(&sin, 0, sizeof(sin));
		sin.sin_family = AF_INET;
		sin.sin_port = htons(atoi(argv[3]));
		if (inet_aton(argv[2], &sin.sin_addr) == 0)
			errx(1, "bad address %s", argv[2]);
		if (connect(fd, (struct sockaddr *)&sin, sizeof(sin)) < 0)
			err(1, "connect");
		send_all(fd, atoll(argv[4]) * 1000000LL);
		return 0;
	}
	fprintf(stderr, "usage: tcpbench -s PORT | -r PORT MB | "
	    "-c HOST PORT MB\n");
	return 2;
}
