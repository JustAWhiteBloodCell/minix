/*
 * Interactive bash on a pseudo-terminal: job control and the keys of the
 * terminal.
 *
 * The test starts "bash -i" as the session leader of a new pseudo-terminal,
 * then types commands and keys on the master side, as a user does:
 *
 *   - Ctrl+C stops a foreground job with SIGINT. The status is 130.
 *   - Ctrl+Z stops a foreground job with SIGTSTP. The status is 128 plus
 *     the number of SIGTSTP.
 *     "bg" continues it in the background, "fg" brings it back.
 *   - A background job that reads the terminal stops with SIGTTIN.
 *   - "exit" ends the shell.
 *
 * Each command prints a marker that contains an arithmetic expansion,
 * for example "echo M-$((40+2))". The terminal echoes the command with
 * the expression, so only the output of the shell contains "M-42".
 */

#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <util.h>

#define WAIT_SECONDS 10

static int master;
static char buf[16384];
static size_t len;
static int failures;

/* Write S to the terminal, as typed keys. */
static void
type(const char *s)
{
	if (write(master, s, strlen(s)) != (ssize_t)strlen(s)) {
		perror("write");
		exit(2);
	}
}

/*
 * Read the output of the terminal until it contains WANT after the
 * previous match. Return 1 if it does, 0 after WAIT_SECONDS.
 */
static int
expect(const char *want)
{
	time_t end = time(NULL) + WAIT_SECONDS;
	struct pollfd pfd = { master, POLLIN, 0 };
	char *hit;
	ssize_t n;

	for (;;) {
		buf[len] = '\0';
		if ((hit = strstr(buf, want)) != NULL) {
			/* Drop the output up to the end of the match. */
			hit += strlen(want);
			len -= hit - buf;
			memmove(buf, hit, len);
			return 1;
		}
		if (time(NULL) >= end)
			return 0;
		if (poll(&pfd, 1, 1000) <= 0)
			continue;
		if (len >= sizeof(buf) - 1) {
			/* Keep the last half of the output. */
			memmove(buf, buf + len / 2, len - len / 2);
			len -= len / 2;
		}
		n = read(master, buf + len, sizeof(buf) - 1 - len);
		if (n <= 0)
			return 0;
		len += n;
	}
}

static void
check(const char *what, const char *want)
{
	if (expect(want)) {
		printf("ok: %s\n", what);
	} else {
		buf[len] = '\0';
		printf("FAIL: %s: no \"%s\" in the output:\n%s\n", what, want,
		    buf);
		failures++;
	}
}

int
main(void)
{
	char want[32];
	pid_t pid;
	int status;

	pid = forkpty(&master, NULL, NULL, NULL);
	if (pid < 0) {
		perror("forkpty");
		return 2;
	}
	if (pid == 0) {
		setenv("PS1", "$ ", 1);
		setenv("TERM", "dumb", 1);
		execl("/bin/bash", "bash", "--norc", "--noprofile", "-i",
		    (char *)NULL);
		perror("/bin/bash");
		_exit(127);
	}

	type("echo READY-$((40+2))\n");
	check("the shell starts", "READY-42");

	type("sleep 100\n");
	sleep(1);
	type("\003");
	type("echo INT-$?-$((1+1))\n");
	check("Ctrl+C stops a foreground job", "INT-130-2");

	type("sleep 100\n");
	sleep(1);
	type("\032");
	check("Ctrl+Z stops a foreground job", "Stopped");
	type("echo TSTP-$?-$((1+1))\n");
	snprintf(want, sizeof(want), "TSTP-%d-2", 128 + SIGTSTP);
	check("the status of the stopped job", want);
	type("bg; jobs; echo BG-$((1+1))\n");
	check("bg continues the job", "Running");
	check("bg returns the prompt", "BG-2");
	type("fg\n");
	sleep(1);
	type("\003");
	type("echo FG-$?-$((1+1))\n");
	check("fg brings the job back for Ctrl+C", "FG-130-2");

	type("cat &\n");
	sleep(1);
	type("jobs; echo TTIN-$((1+1))\n");
	check("a background read stops the job", "Stopped");
	check("the shell reads after the stop", "TTIN-2");
	/* "wait" does not wait for a job that is stopped, and "exit" does not end
	 * a shell with a stopped job. "wait -f" waits for the end of the job.
	 */
	type("kill -KILL %1; wait -f %1; echo KILLED-$((1+1))\n");
	check("kill ends the stopped job", "KILLED-2");

	type("exit\n");
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		printf("FAIL: exit: status 0x%x\n", status);
		failures++;
	} else
		printf("ok: exit ends the shell\n");

	return failures != 0;
}
