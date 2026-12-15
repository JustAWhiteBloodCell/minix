#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <sys/lwp.h>

#include <errno.h>
#include <lwp.h>
#include <string.h>
#include <time.h>

/*
 * Park and unpark threads: the base of the mutexes and condition variables
 * of libpthread. PM keeps an "unparked" mark for each thread, so an unpark
 * that comes before the park is not lost. The hint arguments are for the
 * NetBSD kernel only.
 */

/*
 * Wait until another thread unparks the caller, a signal comes, or the time
 * 'ts' comes. First unpark thread 'unpark', if it is not 0.
 */
int
_lwp_park(clockid_t clock_id, int flags, const struct timespec *ts,
	lwpid_t unpark, const void *hint, const void *unparkhint)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_park.clock_id = clock_id;
	m.m_lc_pm_park.unpark = unpark;
	if (ts != NULL) {
		m.m_lc_pm_park.flags = PM_PARK_TIMEOUT;
		if (flags & TIMER_ABSTIME)
			m.m_lc_pm_park.flags |= PM_PARK_ABSTIME;
		m.m_lc_pm_park.sec = ts->tv_sec;
		m.m_lc_pm_park.nsec = ts->tv_nsec;
	}

	return _syscall(PM_PROC_NR, PM_THREAD_PARK, &m) < 0 ? -1 : 0;
}

static int
unpark_call(lwpid_t lwp, const lwpid_t *lwps, size_t count, int flags)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_lwp.lwp = lwp;
	m.m_lc_pm_lwp.addr = (vir_bytes)lwps;
	m.m_lc_pm_lwp.count = count;
	m.m_lc_pm_lwp.flags = flags;

	return _syscall(PM_PROC_NR, PM_THREAD_UNPARK, &m);
}

int
_lwp_unpark(lwpid_t lwp, const void *hint)
{

	return unpark_call(lwp, NULL, 0, 0) < 0 ? -1 : 0;
}

/*
 * Unpark the threads in 'lwps'. With 'lwps' NULL, return the most threads
 * that one call accepts.
 */
ssize_t
_lwp_unpark_all(const lwpid_t *lwps, size_t count, const void *hint)
{
	size_t max, n;
	int r;

	if ((r = unpark_call(0, NULL, 0, 0)) < 0)
		return -1;
	max = (size_t)r;
	if (lwps == NULL)
		return (ssize_t)max;

	for (; count > 0; lwps += n, count -= n) {
		n = count < max ? count : max;
		if (unpark_call(0, lwps, n, 0) < 0)
			return -1;
	}
	return 0;
}

/*
 * Interrupt the call of thread 'lwp' with EINTR: a park, or a call that
 * waits, for example read(2). Fail with ENODEV if 'lwp' is the caller.
 */
int
_lwp_wakeup(lwpid_t lwp)
{

	return unpark_call(lwp, NULL, 0, PM_UNPARK_WAKEUP) < 0 ? -1 : 0;
}
