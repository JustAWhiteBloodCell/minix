#include <sys/cdefs.h>
#include "namespace.h"

#include <errno.h>
#include <time.h>
#include <sys/time.h>

/*
 * Give the clock of the CPU time of process 'pid' (0: the calling process).
 * Return an error number, as POSIX gives.
 */
int
clock_getcpuclockid(pid_t pid, clockid_t *clock_id)
{
	struct timespec ts;
	clockid_t clk;
	int serrno, r;

	if (pid < 0 || pid > __CLOCK_CPUTIME_MASK)
		return ESRCH;
	clk = CLOCK_PROCESS_CPUTIME_ID | pid;

	/* The clock of a process that does not exist gives an error. */
	serrno = errno;
	r = clock_gettime(clk, &ts) == 0 ? 0 : errno;
	errno = serrno;
	if (r != 0)
		return r == EINVAL ? ESRCH : r;
	*clock_id = clk;
	return 0;
}
