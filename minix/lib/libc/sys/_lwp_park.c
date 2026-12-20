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
 * of libpthread. The kernel does the PARK and UNPARK calls; it keeps an
 * "unparked" mark for each thread, so that an unpark that comes before the
 * park is not lost. Without these calls in the kernel, PM does them. The
 * thread ID is the endpoint of the thread; the ID 0 is no thread. The hint
 * arguments are for the NetBSD kernel only.
 */

static int
kernel_result(int r)
{

	if (r != 0) {
		errno = -r;
		return -1;
	}
	return 0;
}

/*
 * Wait until another thread unparks the caller, a signal comes, or the time
 * 'ts' comes. First unpark thread 'unpark', if it is not 0.
 */
int
_lwp_park(clockid_t clock_id, int flags, const struct timespec *ts,
	lwpid_t unpark, const void *hint, const void *unparkhint)
{
	struct minix_park mp;
	message m;

	if (_minix_ipcvecs.park != NULL) {
		if (ts != NULL) {
			mp.mp_clock = clock_id;
			mp.mp_flags = flags & TIMER_ABSTIME;
			mp.mp_sec = ts->tv_sec;
			mp.mp_nsec = ts->tv_nsec;
		}
		return kernel_result(_ipc_park(unpark != 0 ? unpark : NONE,
		    ts != NULL ? &mp : NULL));
	}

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

	if (_minix_ipcvecs.unpark != NULL)
		return kernel_result(_ipc_unpark(lwp != 0 ? lwp : NONE, NULL));
	return unpark_call(lwp, NULL, 0, 0) < 0 ? -1 : 0;
}

/*
 * Unpark the threads in 'lwps'. With 'lwps' NULL, return the most threads
 * that one call accepts.
 */
ssize_t
_lwp_unpark_all(const lwpid_t *lwps, size_t count, const void *hint)
{
	endpoint_t buf[UNPARK_MAX];
	size_t max, n;
	int r;

	if (_minix_ipcvecs.unpark != NULL) {
		if (lwps == NULL)
			return UNPARK_MAX;
		/* The kernel cannot copy from a page that is not present:
		 * copy the IDs to the stack, which is present.
		 */
		for (; count > 0; lwps += n, count -= n) {
			n = count < UNPARK_MAX ? count : UNPARK_MAX;
			memcpy(buf, lwps, n * sizeof(buf[0]));
			if (kernel_result(_ipc_unpark((endpoint_t)n,
			    buf)) < 0)
				return -1;
		}
		return 0;
	}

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
