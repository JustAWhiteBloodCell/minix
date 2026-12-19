#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>

/*
 * Close all file descriptors from 'fd' up. As on NetBSD, it is not an
 * error if no descriptor in the range is open; the only error is a
 * negative 'fd'.
 */
int closefrom(int fd)
{
	int f;

	if (fd < 0) {
		errno = EBADF;
		return -1;
	}

	for (f = fd; f < OPEN_MAX; f++)
		(void)close(f);

	return 0;
}
