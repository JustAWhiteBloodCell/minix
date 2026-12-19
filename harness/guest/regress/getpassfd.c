/*
 * getpassfd(3) and getpass_r(3) read a password. OpenSSH uses
 * getpassfd through readpassphrase(3).
 *
 * Root cause of the check: <unistd.h> declared getpassfd and getpass_r,
 * but libc did not have them. The getpass.c of MINIX replaced the
 * getpass.c of NetBSD and had only getpass, with a limit of 32
 * characters. libc uses the getpass.c of NetBSD.
 *
 * The check gives the input through a pipe (not a terminal), thus the
 * functions do not change the terminal settings.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d: %s)\n", what, errno, strerror(errno));
	failures++;
}

/* Make a pipe that holds 'text'. Return its read end. */
static int
input(const char *text)
{
	int fds[2];

	if (pipe(fds) != 0) {
		fail("pipe");
		return -1;
	}
	if (write(fds[1], text, strlen(text)) != (ssize_t)strlen(text))
		fail("write");
	close(fds[1]);
	return fds[0];
}

int
main(void)
{
	char buf[128], prompt[32], longpw[66];
	int fd[3], out[2];
	ssize_t n;
	char *pw;

	alarm(30);
	if (pipe(out) != 0) {
		fail("pipe");
		return 1;
	}

	/* getpassfd writes the prompt and reads one line. */
	fd[0] = input("secret\nnext\n");
	fd[1] = fd[2] = out[1];
	pw = getpassfd("Password:", buf, sizeof(buf), fd, GETPASS_NO_BEEP, 0);
	if (pw == NULL || strcmp(pw, "secret") != 0)
		fail("getpassfd does not give \"secret\"");
	n = read(out[0], prompt, sizeof(prompt) - 1);
	prompt[n > 0 ? n : 0] = '\0';
	if (strcmp(prompt, "Password:") != 0) {
		printf("FAIL: getpassfd wrote the prompt \"%s\"\n", prompt);
		failures++;
	}
	close(fd[0]);

	/* GETPASS_FORCE_UPPER changes the characters. */
	fd[0] = input("secret\n");
	pw = getpassfd("", buf, sizeof(buf), fd,
	    GETPASS_NO_BEEP | GETPASS_FORCE_UPPER, 0);
	if (pw == NULL || strcmp(pw, "SECRET") != 0)
		fail("getpassfd with GETPASS_FORCE_UPPER does not give \"SECRET\"");
	close(fd[0]);

	/* A password of 64 characters (the getpass of MINIX read only 32). */
	memset(longpw, 'p', 64);
	strcpy(longpw + 64, "\n");
	fd[0] = input(longpw);
	longpw[64] = '\0';
	pw = getpassfd("", buf, sizeof(buf), fd, GETPASS_NO_BEEP, 0);
	if (pw == NULL || strcmp(pw, longpw) != 0)
		fail("getpassfd does not give a password of 64 characters");
	close(fd[0]);

	/* No input in the time limit of one second. */
	{
		int fds[2];

		if (pipe(fds) != 0)
			fail("pipe");
		fd[0] = fds[0];
		errno = 0;
		pw = getpassfd("", buf, sizeof(buf), fd, GETPASS_NO_BEEP, 1);
		if (pw != NULL || errno != ETIMEDOUT)
			fail("getpassfd without input does not fail with "
			    "ETIMEDOUT");
		close(fds[0]);
		close(fds[1]);
	}

	/*
	 * getpass_r reads from /dev/tty, or from standard input if the
	 * process has no controlling terminal: setsid() removes it.
	 */
	if (setsid() == -1)
		fail("setsid");
	if (dup2(input("other\n"), STDIN_FILENO) == -1)
		fail("dup2");
	pw = getpass_r("", buf, sizeof(buf));
	if (pw == NULL || strcmp(pw, "other") != 0)
		fail("getpass_r does not give \"other\"");

	return failures != 0;
}
