/*
 * Check RLIMIT_CORE. A child that sets the soft limit to 0 and gets SIGABRT
 * ends without a core file. A child with the default limit makes a core
 * file. getrlimit(2) gives the limit that setrlimit(2) set.
 */
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static int failures;

static void
check(const char *what, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		failures++;
}

/* Run a child that gets SIGABRT; return TRUE if it makes a core file. */
static int
makes_core(int no_core)
{
	char name[32];
	struct stat st;
	pid_t pid;
	int status, found;

	if ((pid = fork()) == 0) {
		struct rlimit rl = { 0, RLIM_INFINITY };

		if (no_core && setrlimit(RLIMIT_CORE, &rl) != 0)
			_exit(1);
		kill(getpid(), SIGABRT);
		_exit(1);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid ||
	    !WIFSIGNALED(status))
		return -1;
	snprintf(name, sizeof(name), "core.%d", (int)pid);
	found = stat(name, &st) == 0;
	unlink(name);
	return found;
}

int
main(void)
{
	struct rlimit rl = { 0, 0 }, got;

	check("a process with the default limit makes a core file",
	    makes_core(0) == 1);
	check("a process with RLIMIT_CORE 0 makes no core file",
	    makes_core(1) == 0);

	rl.rlim_cur = 4096;
	rl.rlim_max = 8192;
	check("getrlimit gives the limit that setrlimit set",
	    setrlimit(RLIMIT_CORE, &rl) == 0 &&
	    getrlimit(RLIMIT_CORE, &got) == 0 &&
	    got.rlim_cur == 4096 && got.rlim_max == 8192);
	rl.rlim_cur = 9000;
	check("a soft limit above the hard limit is an error",
	    setrlimit(RLIMIT_CORE, &rl) == -1);
	return failures ? 1 : 0;
}
