/*
 * issetugid(2) after a change of a user or group ID.
 *
 * As on NetBSD and FreeBSD, issetugid() gives 1 after the process changed
 * a user or group ID (setuid, seteuid, setgid, setegid, setgroups), until
 * its next exec. A child of fork gets the value. A call that does not
 * change an ID does not change the value.
 *
 * Root cause: PM set the TAINTED flag only at exec (a set-user-ID file, or
 * different real and effective IDs), not for a change of an ID.
 *
 * Run as root.
 */
#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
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

/* Run 'test' in a child and give its exit status. */
static int
in_child(int (*test)(void))
{
	pid_t pid;
	int status;

	if ((pid = fork()) == 0)
		_exit(test());
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
		return 99;
	return WEXITSTATUS(status);
}

static int
same_ids(void)
{
	/* No ID changes. */
	if (setuid(getuid()) != 0 || setgid(getgid()) != 0)
		return 2;
	return issetugid() == 0 ? 0 : 1;
}

static int
change_euid(void)
{
	pid_t pid;
	int status;

	if (seteuid(2) != 0)
		return 2;
	if (issetugid() != 1)
		return 1;
	if ((pid = fork()) == 0)
		_exit(issetugid() == 1 ? 0 : 1);
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0)
		return 3;
	/* Back to the old ID: the process stays marked. */
	if (seteuid(0) != 0 || issetugid() != 1)
		return 4;
	return 0;
}

static int
change_groups(void)
{
	gid_t g = 5;

	if (setgroups(1, &g) != 0)
		return 2;
	return issetugid() == 1 ? 0 : 1;
}

static int
exec_clears(void)
{
	pid_t pid;
	int status;

	if (setegid(5) != 0 || setegid(0) != 0 || issetugid() != 1)
		return 2;
	/* After exec, with the same real and effective IDs, the mark goes. */
	if ((pid = fork()) == 0) {
		char *e[] = { "./issetugid", "--check-clear", NULL };

		execv(e[0], e);
		_exit(7);
	}
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
		return 3;
	return WEXITSTATUS(status) == 0 ? 0 : 1;
}

int
main(int argc, char **argv)
{
	int r;

	alarm(20);
	if (argc > 1 && strcmp(argv[1], "--check-clear") == 0)
		return issetugid() == 0 ? 0 : 1;
	if (getuid() != 0) {
		printf("FAIL: run as root\n");
		return 1;
	}
	if (issetugid() != 0)
		fail("issetugid at the start");
	if ((r = in_child(same_ids)) != 0) {
		printf("FAIL: a call with the same IDs: %d\n", r);
		failures++;
	}
	if ((r = in_child(change_euid)) != 0) {
		printf("FAIL: seteuid: %d\n", r);
		failures++;
	}
	if ((r = in_child(change_groups)) != 0) {
		printf("FAIL: setgroups: %d\n", r);
		failures++;
	}
	if ((r = in_child(exec_clears)) != 0) {
		printf("FAIL: exec after setegid: %d\n", r);
		failures++;
	}
	if (failures == 0)
		printf("ok\n");
	return failures != 0;
}
