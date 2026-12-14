#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <sys/sched.h>

#include <errno.h>
#include <sched.h>
#include <string.h>

/* <sched.h> renames sched_yield() for programs; this is the system call. */
#undef sched_yield

/* All threads of the process. */
#define P_ALL_LWPS	0

/*
 * Scheduling calls. SCHED supplies one policy for user processes: the
 * policy SCHED_OTHER, with priority 0. The real-time policies are not
 * available.
 */

#ifdef __weak_alias
__weak_alias(_sys_sched_yield, sched_yield)
#endif

/* Let other threads and processes run. */
int
sched_yield(void)
{
	message m;

	memset(&m, 0, sizeof(m));
	return _syscall(PM_PROC_NR, PM_SCHED_YIELD, &m) < 0 ? -1 : 0;
}

int
_sched_getparam(pid_t pid, lwpid_t lid, int *policy, struct sched_param *sp)
{

	if (policy != NULL)
		*policy = SCHED_OTHER;
	if (sp != NULL)
		sp->sched_priority = 0;
	return 0;
}

int
_sched_setparam(pid_t pid, lwpid_t lid, int policy,
	const struct sched_param *sp)
{

	if ((policy != SCHED_NONE && policy != SCHED_OTHER) ||
	    sp->sched_priority != 0) {
		errno = EPERM;
		return -1;
	}
	return 0;
}

int
_sched_getaffinity(pid_t pid, lwpid_t lid, size_t size, cpuset_t *cpuset)
{

	errno = ENOTSUP;
	return -1;
}

int
_sched_setaffinity(pid_t pid, lwpid_t lid, size_t size,
	const cpuset_t *cpuset)
{

	errno = ENOTSUP;
	return -1;
}

int
sched_getparam(pid_t pid, struct sched_param *sp)
{

	return _sched_getparam(pid, P_ALL_LWPS, NULL, sp);
}

int
sched_setparam(pid_t pid, const struct sched_param *sp)
{

	return _sched_setparam(pid, P_ALL_LWPS, SCHED_NONE, sp);
}

int
sched_getscheduler(pid_t pid)
{

	return SCHED_OTHER;
}

int
sched_setscheduler(pid_t pid, int policy, const struct sched_param *sp)
{

	if (_sched_setparam(pid, P_ALL_LWPS, policy, sp) < 0)
		return -1;
	return SCHED_OTHER;
}

int
sched_get_priority_max(int policy)
{

	if (policy < SCHED_OTHER || policy > SCHED_RR) {
		errno = EINVAL;
		return -1;
	}
	return 0;
}

int
sched_get_priority_min(int policy)
{

	return sched_get_priority_max(policy);
}
