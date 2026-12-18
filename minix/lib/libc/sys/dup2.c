#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <sys/resource.h>

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

int dup2(fd, fd2)
int fd, fd2;
{
/* The behavior of dup2 is defined by POSIX in 6.2.1.2 as almost, but not
 * quite the same as fcntl.
 */

  struct rlimit rl;

  /* fd2 must be below the limit of the process (RLIMIT_NOFILE). Check it
   * before the close of fd2.
   */
  if (fd2 < 0 || getrlimit(RLIMIT_NOFILE, &rl) != 0 ||
      (rlim_t)fd2 >= rl.rlim_cur) {
	errno = EBADF;
	return(-1);
  }

  /* Check to see if fildes is valid. */
  if (fcntl(fd, F_GETFL) < 0) {
	/* 'fd' is not valid. */
	return(-1);
  } else {
	/* 'fd' is valid. */
	if (fd == fd2) return(fd2);
	close(fd2);
	return(fcntl(fd, F_DUPFD, fd2));
  }
}
