/*
 * RLIMIT_NOFILE: a process gets no file descriptor at or above the soft
 * limit. open(2) and dup(2) give EMFILE, fcntl(F_DUPFD) with an argument at
 * or above the limit gives EINVAL, and dup2(2) to such a descriptor gives
 * EBADF. Descriptors that are open above a new lower limit stay open. Only
 * the superuser can make the hard limit larger. fork(2) and execve(2) keep
 * the limits.
 *
 * Root cause that the checks show: VFS gives the file descriptors, but VFS
 * had no limit for each process: getrlimit(2) gave OPEN_MAX, and
 * setrlimit(2) accepted each value and kept none.
 */
#include <sys/resource.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
check(const char *what, int ok)
{
	printf("%s: %s\n", ok ? "ok" : "FAIL", what);
	failures += !ok;
}

static int
setnofile(rlim_t cur, rlim_t max)
{
	struct rlimit rl;

	rl.rlim_cur = cur;
	rl.rlim_max = max;
	return setrlimit(RLIMIT_NOFILE, &rl);
}

int
main(int argc, char **argv)
{
	struct rlimit rl, orig;
	int fd, last = -1, status;
	pid_t pid;

	alarm(30);

	/* After execve: print the limit for the parent. */
	if (argc == 2 && strcmp(argv[1], "show") == 0) {
		getrlimit(RLIMIT_NOFILE, &rl);
		return rl.rlim_cur == 16 ? 0 : 1;
	}

	check("getrlimit RLIMIT_NOFILE", getrlimit(RLIMIT_NOFILE, &orig) == 0 &&
	    orig.rlim_cur <= orig.rlim_max && orig.rlim_cur > 16);

	/* Keep a descriptor above the new limit. */
	check("dup2 to descriptor 40", dup2(0, 40) == 40);

	check("setrlimit RLIMIT_NOFILE 16", setnofile(16, orig.rlim_max) == 0);
	check("getrlimit gives the new soft limit",
	    getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur == 16 &&
	    rl.rlim_max == orig.rlim_max);

	/* Open descriptors until the limit. */
	while ((fd = open("/dev/null", O_RDONLY)) >= 0)
		last = fd;
	check("open gives EMFILE at the limit", errno == EMFILE);
	check("the last descriptor is below the limit", last == 15);
	check("dup gives EMFILE", dup(0) == -1 && errno == EMFILE);
	close(last);
	check("fcntl F_DUPFD at the limit gives EINVAL",
	    fcntl(0, F_DUPFD, 16) == -1 && errno == EINVAL);
	check("dup2 to the limit gives EBADF",
	    dup2(0, 16) == -1 && errno == EBADF);
	check("a descriptor above the limit stays open",
	    fcntl(40, F_GETFD) >= 0);
	check("dup2 below the limit", dup2(0, last) == last);
	close(last);

	/* fork and execve keep the limit. */
	if ((pid = fork()) == 0) {
		getrlimit(RLIMIT_NOFILE, &rl);
		_exit(rl.rlim_cur == 16 ? 0 : 1);
	}
	waitpid(pid, &status, 0);
	check("fork keeps the limit", WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0);
	if ((pid = fork()) == 0) {
		execl(argv[0], argv[0], "show", (char *)NULL);
		_exit(2);
	}
	waitpid(pid, &status, 0);
	check("execve keeps the limit", WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0);

	/* The soft limit must not be larger than the hard limit. */
	check("soft limit above the hard limit gives EINVAL",
	    setnofile(32, 20) == -1 && errno == EINVAL);

	/* Only the superuser can make the hard limit larger. */
	if ((pid = fork()) == 0) {
		if (setnofile(16, 20) != 0 || setuid(9999) != 0)
			_exit(2);
		if (setnofile(16, 30) == 0 || errno != EPERM)
			_exit(3);
		_exit(setnofile(10, 18) == 0 ? 0 : 4);
	}
	waitpid(pid, &status, 0);
	check("only the superuser makes the hard limit larger",
	    WIFEXITED(status) && WEXITSTATUS(status) == 0);

	check("restore the limits",
	    setnofile(orig.rlim_cur, orig.rlim_max) == 0);
	/* Descriptor 15 is free; the second open must go above the limit. */
	open("/dev/null", O_RDONLY);
	check("open works after the limit is larger",
	    open("/dev/null", O_RDONLY) == 16);
	return failures != 0;
}
