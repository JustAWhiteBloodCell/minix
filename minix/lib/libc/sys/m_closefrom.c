#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

/*
 * Close all file descriptors from 'fd' up. As on NetBSD, it is not an
 * error if no descriptor in the range is open; the only error is a
 * negative 'fd'.
 */
int closefrom(int fd)
{

	return fcntl(fd, F_CLOSEM);
}
