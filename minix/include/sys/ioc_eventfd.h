/*	sys/ioc_eventfd.h - the interface of the eventfd driver.
 *
 * libc uses /dev/eventfd for eventfd(2). Each open of /dev/eventfd gives a
 * new event counter (a clone). EFDIOC_INIT sets the start value and the
 * semaphore mode, once, before the first read or write. Then:
 *
 * - write(2) of 8 bytes adds the value to the counter. The value
 *   0xffffffffffffffff is not permitted. A write waits while the counter
 *   would be more than 0xfffffffffffffffe.
 * - read(2) of 8 bytes or more waits until the counter is not 0. Then it
 *   gives the counter and sets it to 0, or in the semaphore mode, it
 *   gives 1 and decrements the counter.
 * - select(2) tells if the counter is not 0 (read) or if a write of 1 can
 *   continue (write).
 * - O_NONBLOCK on the descriptor gives EAGAIN instead of a wait.
 */

#ifndef _SYS_IOC_EVENTFD_H
#define _SYS_IOC_EVENTFD_H

#include <minix/ioctl.h>
#include <sys/types.h>

#define EVENTFD_DEVICE	"/dev/eventfd"

struct eventfd_init {
	uint64_t	initval;	/* the start value of the counter */
	int		semaphore;	/* 1: the semaphore mode */
};

#define EFDIOC_INIT	_IOW('j', 1, struct eventfd_init)

#endif /* _SYS_IOC_EVENTFD_H */
