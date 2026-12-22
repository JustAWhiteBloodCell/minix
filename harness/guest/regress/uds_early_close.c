/*
 * A client of a UNIX domain socket connects, writes, closes its socket and exits
 * before the server calls accept(2). accept(2) must return the connection: the server
 * reads the data of the client, and then the end of the file.
 *
 * Root cause of the failure: the close of a socket that no accept(2) had returned
 * removed the connection from the queue of the listening socket. The server waited in
 * accept(2) without an end (posix test 56 stopped in this way on a busy host).
 *
 * The check also closes listening sockets with such connections on the queue, more
 * times than the service has sockets: the service must free them.
 */
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define PATH	"uds_early_close.sock"
#define TEXT	"hello"
#define CLIENTS	3
#define ROUNDS	300

static struct sockaddr_un addr;
static int failures;

static void
fail(const char *what)
{

	printf("FAIL: %s (errno %d)\n", what, errno);
	failures++;
}

static int
make_server(int type)
{
	int s;

	unlink(PATH);
	if ((s = socket(AF_UNIX, type, 0)) == -1 ||
	    bind(s, (struct sockaddr *)&addr, sizeof(addr)) == -1 ||
	    listen(s, CLIENTS) == -1) {
		fail("no listening socket");
		return -1;
	}
	return s;
}

/* Connect, write the text and the number of the client, and close. */
static int
client(int type, int n)
{
	char buf[sizeof(TEXT)];
	int c, r;

	memcpy(buf, TEXT, sizeof(TEXT));
	buf[sizeof(TEXT) - 1] = '0' + n;
	if ((c = socket(AF_UNIX, type, 0)) == -1)
		return -1;
	r = connect(c, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
	    write(c, buf, sizeof(buf)) == sizeof(buf) ? 0 : -1;
	close(c);
	return r;
}

static void
check_accept(int type, const char *name)
{
	struct sockaddr_un from;
	struct pollfd pfd;
	socklen_t len;
	char buf[32];
	pid_t pid;
	int i, s, c, status;

	if ((s = make_server(type)) == -1)
		return;
	for (i = 0; i < CLIENTS; i++) {
		if ((pid = fork()) == 0)
			_exit(client(type, i) == 0 ? 0 : 1);
		if (waitpid(pid, &status, 0) != pid || status != 0)
			fail("the client cannot connect and write");
	}
	for (i = 0; i < CLIENTS; i++) {
		pfd.fd = s;
		pfd.events = POLLIN;
		if (poll(&pfd, 1, 0) != 1) {
			fail("poll finds no connection");
			break;
		}
		len = sizeof(from);
		if ((c = accept(s, (struct sockaddr *)&from, &len)) == -1) {
			fail("accept");
			break;
		}
		if (read(c, buf, sizeof(buf)) != sizeof(TEXT) ||
		    memcmp(buf, TEXT, sizeof(TEXT) - 1) != 0 ||
		    buf[sizeof(TEXT) - 1] != '0' + i)
			fail("wrong data");
		if (read(c, buf, sizeof(buf)) != 0)
			fail("no end of file after the data");
		if (write(c, buf, 1) != -1 || errno != EPIPE)
			fail("a write does not give EPIPE");
		close(c);
	}
	if (poll(&pfd, 1, 0) != 0)
		fail("poll finds one more connection");
	close(s);
	printf("%s: %d connections\n", name, i);
}

static void
check_free(void)
{
	int i, j, s;

	for (i = 0; i < ROUNDS && failures == 0; i++) {
		if ((s = make_server(SOCK_STREAM)) == -1)
			return;
		for (j = 0; j < CLIENTS; j++)
			if (client(SOCK_STREAM, j) == -1)
				fail("a client cannot connect after some rounds");
		close(s);
	}
}

int
main(void)
{

	addr.sun_family = AF_UNIX;
	strcpy(addr.sun_path, PATH);
	signal(SIGPIPE, SIG_IGN);
	alarm(15);
	check_accept(SOCK_STREAM, "stream");
	check_accept(SOCK_SEQPACKET, "seqpacket");
	check_free();
	unlink(PATH);
	if (failures == 0)
		printf("ok\n");
	return failures != 0;
}
