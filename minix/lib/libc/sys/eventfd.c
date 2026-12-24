#include <sys/cdefs.h>
#include "namespace.h"

#include <sys/types.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/ioc_eventfd.h>

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

/*
 * Event counters: eventfd(2). The eventfd driver keeps the counters; see
 * <sys/ioc_eventfd.h>. An event counter is a file descriptor of
 * /dev/eventfd.
 */
int
eventfd(unsigned int initval, int flags)
{
	struct eventfd_init init;
	int fd, saved;

	if (flags & ~(EFD_SEMAPHORE | EFD_CLOEXEC | EFD_NONBLOCK)) {
		errno = EINVAL;
		return -1;
	}
	fd = open(EVENTFD_DEVICE, O_RDWR | (flags & (EFD_CLOEXEC |
	    EFD_NONBLOCK)));
	if (fd < 0)
		return -1;
	init.initval = initval;
	init.semaphore = (flags & EFD_SEMAPHORE) != 0;
	if (ioctl(fd, EFDIOC_INIT, &init) != 0) {
		saved = errno;
		(void)close(fd);
		errno = saved;
		return -1;
	}
	return fd;
}

int
eventfd_read(int fd, eventfd_t *value)
{

	return read(fd, value, sizeof(*value)) == sizeof(*value) ? 0 : -1;
}

int
eventfd_write(int fd, eventfd_t value)
{

	return write(fd, &value, sizeof(value)) == sizeof(value) ? 0 : -1;
}
