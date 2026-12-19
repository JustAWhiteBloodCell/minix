/*
 * The master side of a pseudo-terminal reads the output that the slave
 * side wrote before its last close, then EOF.
 *
 * sshd reads the output of a command with a terminal (ssh -tt) from the
 * master side after the command ends. Root cause of the check: the last
 * close of the slave side discarded the output buffer (tty_ocancel), and
 * a read of the master side after the close gave EOF at once. Thus the
 * last output of the command was lost.
 *
 * The output stays only while the master side is open: when both sides
 * are closed, the next user of the pair must not get it.
 *
 * The test first leaves output that nobody reads in a pair and closes it.
 * Then it writes to the slave side of a new pair in a child, which then
 * ends. After the child ends, the master side must give all the data of
 * the child and nothing more, then EOF.
 */
#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <util.h>

#define MSG	"the last output of the command\n"

int
main(void)
{
	char buf[256], got[256];
	struct pollfd p;
	size_t total = 0;
	ssize_t n;
	int m, s, st, fail = 0;
	pid_t pid;

	alarm(20);
	if (openpty(&m, &s, NULL, NULL, NULL) < 0) {
		printf("FAIL: openpty: %s\n", strerror(errno));
		return 1;
	}
	(void)write(s, "not read\n", 9);
	close(s);
	close(m);

	if (openpty(&m, &s, NULL, NULL, NULL) < 0) {
		printf("FAIL: openpty: %s\n", strerror(errno));
		return 1;
	}
	if ((pid = fork()) == 0) {
		close(m);
		(void)write(s, MSG, strlen(MSG));
		_exit(0);
	}
	close(s);
	if (waitpid(pid, &st, 0) != pid) {
		printf("FAIL: waitpid: %s\n", strerror(errno));
		return 1;
	}

	/* The output: "\r\n" for "\n" (ONLCR). */
	for (;;) {
		p.fd = m;
		p.events = POLLIN;
		if (poll(&p, 1, 5000) != 1) {
			printf("FAIL: the master side is not readable\n");
			fail = 1;
			break;
		}
		n = read(m, buf, sizeof(buf));
		if (n < 0) {
			printf("FAIL: read: %s\n", strerror(errno));
			fail = 1;
			break;
		}
		if (n == 0)
			break;
		if (total + n < sizeof(got))
			memcpy(got + total, buf, n);
		total += n;
	}
	if (total != strlen(MSG) + 1 ||
	    memcmp(got, MSG, strlen(MSG) - 1) != 0) {
		printf("FAIL: the master side gave %zu bytes after the slave "
		    "side closed, not %zu\n", total, strlen(MSG) + 1);
		if (total < sizeof(got))
			printf("the bytes: \"%.*s\"\n", (int)total, got);
		fail = 1;
	}
	return fail;
}
