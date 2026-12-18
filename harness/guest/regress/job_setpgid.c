/*
 * setpgid(2) of a child: a parent can put its child in a process group
 * only before the child does exec. After the exec, setpgid(2) gives
 * EACCES (POSIX). A shell with job control calls setpgid(2) in the parent
 * and in the child; it ignores EACCES from the parent when the child was
 * first.
 */
#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static int failures;

static void
check(int ok, const char *title)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

/* Start a child that waits. With 'exec', the child does exec first; the
 * parent knows that the exec is done when the pipe closes (close on exec).
 */
static pid_t
child(int exec)
{
	int fds[2];
	char c;
	pid_t pid;

	if (pipe(fds) == -1)
		return -1;
	fcntl(fds[1], F_SETFD, FD_CLOEXEC);
	pid = fork();
	if (pid == 0) {
		close(fds[0]);
		if (exec)
			execl("/bin/sleep", "sleep", "30", (char *)NULL);
		close(fds[1]);
		for (;;)
			pause();
	}
	close(fds[1]);
	while (read(fds[0], &c, 1) > 0)
		;
	close(fds[0]);
	return pid;
}

static void
end(pid_t pid)
{
	int status;

	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
}

int
main(void)
{
	pid_t pid;
	int r;

	pid = child(0);
	check(setpgid(pid, pid) == 0 && getpgid(pid) == pid,
	    "setpgid of a child before exec puts it in a new group");
	end(pid);

	pid = child(1);
	errno = 0;
	r = setpgid(pid, pid);
	check(r == -1 && errno == EACCES && getpgid(pid) == getpgrp(),
	    "setpgid of a child after exec gives EACCES");
	end(pid);

	check(setpgid(0, 0) == 0 || errno == EPERM,
	    "setpgid of the process itself is not EACCES");
	return failures != 0;
}
