#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <sys/atomic.h>
#include <sys/time.h>

#include <errno.h>
#include <time.h>

/*
 * Waits on a 32-bit word that can be in memory that processes share: the
 * WAITADDR and WAKEADDR calls of the kernel. libpthread uses them for the
 * process-shared mutexes and condition variables. The functions return 0
 * or an error number; they do not set errno.
 *
 * The kernel finds the word by its physical address. The page must be
 * present and writable; if it is not (EFAULT), a write of the word with
 * its own value (an atomic add of 0) makes it so, and the call is done
 * again.
 */

#define FAULT_TRIES	4

/*
 * Wait until a __minix_wakeaddr() of 'addr', if the word at 'addr' has the
 * value 'value'. With 'abstime', wait at most until that time of clock
 * 'clock_id'. Return 0 after a wake-up, EAGAIN if the word has a different
 * value, EINTR after a signal or another unpark, and ETIMEDOUT.
 */
int
__minix_waitaddr(volatile uint32_t *addr, uint32_t value, clockid_t clock_id,
	const struct timespec *abstime)
{
	struct minix_waitaddr mw;
	int r, tries;

	if (_minix_ipcvecs.waitaddr == NULL)
		return ENOSYS;
	mw.mw_addr = (uint64_t)(uintptr_t)addr;
	mw.mw_value = value;
	mw.mw_flags = 0;
	if (abstime != NULL) {
		mw.mw_flags = MW_TIMEOUT;
		mw.mw_park.mp_clock = clock_id;
		mw.mw_park.mp_flags = TIMER_ABSTIME;
		mw.mw_park.mp_sec = abstime->tv_sec;
		mw.mw_park.mp_nsec = abstime->tv_nsec;
	}
	for (tries = 0; ; tries++) {
		r = -_minix_ipcvecs.waitaddr(&mw);
		if (r != EFAULT || tries == FAULT_TRIES)
			break;
		atomic_add_32(addr, 0);
	}
	/* An unpark that came before the wait ends it at once. */
	if (r == EALREADY)
		r = EINTR;
	return r;
}

/*
 * End the __minix_waitaddr() of at most 'count' threads that wait on the
 * word at 'addr'. Return 0 or an error number.
 */
int
__minix_wakeaddr(volatile uint32_t *addr, int count)
{
	int r, tries;

	if (_minix_ipcvecs.wakeaddr == NULL)
		return ENOSYS;
	for (tries = 0; ; tries++) {
		r = _minix_ipcvecs.wakeaddr(count, (vir_bytes)addr);
		if (r != -EFAULT || tries == FAULT_TRIES)
			break;
		atomic_add_32(addr, 0);
	}
	return r < 0 ? -r : 0;
}

/* Return 1 if the kernel has the WAITADDR and WAKEADDR calls. */
int
__minix_waitaddr_present(void)
{
	return _minix_ipcvecs.waitaddr != NULL &&
	    _minix_ipcvecs.wakeaddr != NULL;
}
