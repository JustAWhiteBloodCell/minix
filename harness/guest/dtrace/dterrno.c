/*
 * Check that an error of the DTrace framework gets to the caller of
 * ioctl(2). The framework gives ENOTTY for a request that it does not know.
 * The driver must send the error, not a positive status: libdtrace uses
 * ENOENT for each processor that is not there, and reads an empty buffer if
 * the ioctl call succeeds.
 */
#include <sys/ioctl.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* A request in the group of the DTrace requests ('x') that has no function. */
#define DTRACEIOC_UNKNOWN	_IO('x', 99)

int
main(void)
{
	int fd, r;

	if ((fd = open("/dev/dtrace/dtrace", O_RDWR)) < 0) {
		perror("open /dev/dtrace/dtrace");
		return 1;
	}
	errno = 0;
	r = ioctl(fd, DTRACEIOC_UNKNOWN);
	printf("ioctl: %d, errno %d (%s)\n", r, errno, strerror(errno));
	close(fd);
	return (r == -1 && errno == ENOTTY) ? 0 : 1;
}
