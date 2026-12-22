/*
 * pmbench OP NPROC CALLS: start NPROC processes. Each process does OP CALLS
 * times. Then write the time of one call in microseconds (the wall time
 * divided by CALLS), the wall time, and the calls of all processes in one
 * second.
 *
 * OP is one of:
 *   getpid   a call to PM that reads its state
 *   sigmask  sigprocmask(2): a call that changes only the caller
 *   signal   kill(2) of the caller itself with a signal handler: the call,
 *            the handler and sigreturn(2)
 *   fork     fork(2), _exit(2) of the child and waitpid(2)
 *   exec     as fork, but the child does execve(2) of this program, which
 *            ends at once
 *
 * The processes start their calls at the same time: they wait for the end of
 * a pipe. With more than one process, the time shows how well PM does the
 * calls of the processes in parallel.
 */
#include <sys/time.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_PROCS	64
#define TIME_LIMIT	120	/* seconds */

static const char *ops[] = {
	"getpid", "sigmask", "signal", "fork", "exec", NULL
};

static char *self;
static volatile sig_atomic_t handled;

static void
handler(int sig)
{

	(void)sig;
	handled++;
}

static double
now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* Do one call. Return 0, or -1 if it fails. */
static int
call(const char *op, int n)
{
	sigset_t set;
	pid_t pid;
	int status;

	if (strcmp(op, "getpid") == 0)
		return getpid() < 0 ? -1 : 0;
	if (strcmp(op, "sigmask") == 0) {
		sigemptyset(&set);
		if (n & 1)
			sigaddset(&set, SIGUSR2);
		return sigprocmask(SIG_SETMASK, &set, NULL);
	}
	if (strcmp(op, "signal") == 0) {
		if (kill(getpid(), SIGUSR1) != 0)
			return -1;
		return handled == n + 1 ? 0 : -1;
	}
	if ((pid = fork()) == -1)
		return -1;
	if (pid == 0) {
		if (strcmp(op, "exec") == 0)
			execl(self, self, (char *)NULL);
		_exit(strcmp(op, "exec") == 0);
	}
	if (waitpid(pid, &status, 0) != pid)
		return -1;
	return status == 0 ? 0 : -1;
}

int
main(int argc, char **argv)
{
	const char *op;
	int nproc, calls, i, j, status, fd[2], failed = 0;
	double t0, t;
	char c;

	if (argc == 1)
		return 0;		/* the program of the exec test */
	if (argc != 4) {
		fprintf(stderr, "usage: pmbench OP NPROC CALLS\n");
		return 2;
	}
	self = argv[0];
	op = argv[1];
	nproc = atoi(argv[2]);
	calls = atoi(argv[3]);
	for (i = 0; ops[i] != NULL && strcmp(ops[i], op) != 0; i++)
		;
	if (ops[i] == NULL || nproc < 1 || nproc > MAX_PROCS || calls < 1) {
		fprintf(stderr, "pmbench: bad operation or count\n");
		return 2;
	}

	alarm(TIME_LIMIT);
	signal(SIGUSR1, handler);
	if (pipe(fd) != 0) {
		perror("pipe");
		return 1;
	}
	for (i = 0; i < nproc; i++) {
		switch (fork()) {
		case -1:
			perror("fork");
			return 1;
		case 0:
			alarm(TIME_LIMIT);
			close(fd[1]);
			(void)read(fd[0], &c, 1);
			close(fd[0]);
			for (j = 0; j < calls; j++) {
				if (call(op, j) != 0) {
					perror(op);
					_exit(1);
				}
			}
			_exit(0);
		}
	}
	close(fd[0]);
	usleep(100000);			/* all processes read the pipe */
	t0 = now();
	close(fd[1]);
	for (i = 0; i < nproc; i++) {
		if (wait(&status) < 0 || status != 0)
			failed = 1;
	}
	t = now() - t0;
	printf("%s n=%d %.2f us/call wall %.3f s %.0f calls/s%s\n", op, nproc,
	    t * 1e6 / calls, t, nproc * calls / t, failed ? " FAILED" : "");
	return failed;
}
