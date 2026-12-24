/*	sys/eventfd.h - event counters with a file descriptor (eventfd(2)).
 *
 * The interface is the interface of NetBSD and Linux. The eventfd driver
 * keeps the counters: see <sys/ioc_eventfd.h>.
 */

#ifndef _SYS_EVENTFD_H
#define _SYS_EVENTFD_H

#include <sys/cdefs.h>
#include <sys/types.h>
#include <sys/fcntl.h>

#define EFD_SEMAPHORE	O_RDWR
#define EFD_CLOEXEC	O_CLOEXEC
#define EFD_NONBLOCK	O_NONBLOCK

typedef uint64_t eventfd_t;

__BEGIN_DECLS
int	eventfd(unsigned int, int);
int	eventfd_read(int, eventfd_t *);
int	eventfd_write(int, eventfd_t);
__END_DECLS

#endif /* _SYS_EVENTFD_H */
