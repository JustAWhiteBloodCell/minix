/*
 * ptrace(T_GETDATA) and ptrace(T_SETDATA) move a whole word (long) of the
 * traced process, also on amd64, where a long has 64 bits.
 *
 * Root cause: libc declared ptrace() with the NetBSD prototype, which
 * gives an int and takes an int, but the MINIX requests T_GETDATA,
 * T_GETUSER and T_SETDATA move a long, as the messages to PM and to the
 * kernel do. On amd64 the upper 32 bits were lost. trace(1) reads
 * p_magic of the kernel process table (T_GETUSER) as part of a long, and
 * stopped with "Kernel magic check failed".
 *
 * The child stops itself (T_OK and SIGSTOP). The parent reads a 64-bit
 * marker of the child with T_GETDATA, writes a different value with
 * T_SETDATA, and the child checks it after T_RESUME.
 */
#include <sys/types.h>
#include <sys/ptrace.h>
#include <sys/wait.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

#define MARKER	0x1122334455667788UL
#define NEWVAL	0x8877665544332211UL

static volatile unsigned long marker = MARKER;

int
main(void)
{
	unsigned long got;
	int status, failures = 0;
	pid_t pid;

	alarm(20);
	if ((pid = fork()) < 0) {
		printf("FAIL: fork\n");
		return 1;
	}
	if (pid == 0) {
		if (ptrace(T_OK, 0, NULL, 0) != 0)
			_exit(2);
		kill(getpid(), SIGSTOP);
		_exit(marker == NEWVAL ? 0 : 3);
	}
	if (waitpid(pid, &status, WUNTRACED) != pid || !WIFSTOPPED(status)) {
		printf("FAIL: the child did not stop (status %#x)\n", status);
		return 1;
	}
	errno = 0;
	got = (unsigned long)ptrace(T_GETDATA, pid, (void *)&marker, 0);
	if (errno != 0) {
		printf("FAIL: T_GETDATA: errno %d\n", errno);
		failures++;
	} else if (got != MARKER) {
		printf("FAIL: T_GETDATA gave %#lx, not %#lx\n", got, MARKER);
		failures++;
	}
	if (ptrace(T_SETDATA, pid, (void *)&marker, (long)NEWVAL) == -1 &&
	    errno != 0) {
		printf("FAIL: T_SETDATA: errno %d\n", errno);
		failures++;
	}
	if (ptrace(T_RESUME, pid, NULL, 0) == -1 && errno != 0) {
		printf("FAIL: T_RESUME: errno %d\n", errno);
		kill(pid, SIGKILL);
	}
	if (waitpid(pid, &status, 0) != pid) {
		printf("FAIL: waitpid\n");
		return 1;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: the child did not get %#lx with T_SETDATA "
		    "(status %#x)\n", NEWVAL, status);
		failures++;
	}
	if (failures == 0)
		printf("ok\n");
	return failures != 0;
}
