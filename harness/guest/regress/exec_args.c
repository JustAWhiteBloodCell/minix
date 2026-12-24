/*
 * exec(2) takes arguments and environment of 1.5 MB, and the main thread has
 * a stack of 8 MB.
 *
 * Root cause: ARG_MAX was 256 KB and the stack of the main thread
 * (DEFAULT_STACK_LIMIT) was 4 MB. Linux gives a quarter of the stack limit
 * (2 MB of 8 MB) to the arguments; FreeBSD has 512 KB, and a stack limit of
 * 8 MB. A long command line (for example xargs, make, or a compiler call
 * with many files) failed with E2BIG, and deep recursion ended with SIGSEGV.
 */
#include <sys/resource.h>
#include <sys/wait.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ARGS_BYTES	(1536 * 1024)	/* bytes of arguments */
#define ARG_LEN		1023		/* bytes of each argument */
#define STACK_BYTES	(6 * 1024 * 1024)

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d)\n", what, errno);
	failures++;
}

/* Use approximately 'bytes' bytes of stack. */
static int
recurse(int bytes)
{
	volatile char buf[4096];

	buf[0] = (char)bytes;
	if (bytes <= (int)sizeof(buf))
		return buf[0];
	return recurse(bytes - (int)sizeof(buf)) + buf[0];
}

int
main(int argc, char **argv)
{
	struct rlimit rl;
	char **args;
	int i, n, status;
	pid_t pid;

	if (argc > 1 && strcmp(argv[1], "child") == 0) {
		/* All arguments arrive intact. */
		for (i = 2; i < argc; i++)
			if (strlen(argv[i]) != ARG_LEN || argv[i][0] != 'a')
				return 1;
		return argc - 2 == ARGS_BYTES / (ARG_LEN + 1) - 2 ? 0 : 2;
	}

	alarm(120);

	if (sysconf(_SC_ARG_MAX) < 2 * 1024 * 1024)
		fail("sysconf(_SC_ARG_MAX) is below 2 MB");
	if (getrlimit(RLIMIT_STACK, &rl) != 0 || rl.rlim_cur < STACK_BYTES)
		fail("RLIMIT_STACK is below 6 MB");

	/* An exec with ARGS_BYTES of arguments. */
	n = ARGS_BYTES / (ARG_LEN + 1);
	if ((args = calloc(n + 1, sizeof(char *))) == NULL) {
		fail("calloc");
		return 1;
	}
	args[0] = argv[0];
	args[1] = "child";
	for (i = 2; i < n; i++) {
		if ((args[i] = malloc(ARG_LEN + 1)) == NULL) {
			fail("malloc");
			return 1;
		}
		memset(args[i], 'a', ARG_LEN);
		args[i][ARG_LEN] = '\0';
	}
	args[n] = NULL;
	if ((pid = fork()) == 0) {
		execv(argv[0], args);
		_exit(100 + errno);
	}
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		printf("FAIL: exec with %d KB of arguments (status %d)\n",
		    ARGS_BYTES / 1024, WIFEXITED(status) ?
		    WEXITSTATUS(status) : -WTERMSIG(status));
		failures++;
	}

	/* The main thread of a new process uses 6 MB of stack. */
	if ((pid = fork()) == 0)
		_exit(recurse(STACK_BYTES) == 12345 ? 1 : 0);
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) {
		printf("FAIL: 6 MB of stack in the main thread (signal %d)\n",
		    WIFSIGNALED(status) ? WTERMSIG(status) : 0);
		failures++;
	}

	if (failures == 0)
		printf("PASS: exec arguments and stack\n");
	return failures != 0;
}
