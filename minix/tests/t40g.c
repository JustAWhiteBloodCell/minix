/* t40g.c
 *
 * Test select on a character driver that has no select hook.
 *
 * Such a device is always ready for read and write, as with seltrue(9) of
 * NetBSD. The test uses /dev/zero: the memory driver has no select hook.
 * If the memory driver gets a select hook, use a different driver.
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <time.h>
#include <errno.h>
#include <string.h>
#include <signal.h>
#include <fcntl.h>

#include "common.h"

int
main(int argc, char **argv)
{
	fd_set rset, wset;
	int fd, retval;

	/* Get subtest number */
	if (argc != 2 || sscanf(argv[1], "%d", &subtest) != 1) {
		printf("Usage: %s subtest_no\n", argv[0]);
		exit(-2);
	}

	/*
	 * Do a select on /dev/zero with no time-out: it must return at once,
	 * with the descriptor ready for read and write.
	 */
	fd = open("/dev/zero", O_RDWR);
	if (fd < 0) em(1, "unable to open /dev/zero");

	FD_ZERO(&rset);
	FD_ZERO(&wset);
	FD_SET(fd, &rset);
	FD_SET(fd, &wset);

	retval = select(fd + 1, &rset, &wset, NULL, NULL);
	if (retval != 2) em(2, "select call was expected to return 2");
	if (!FD_ISSET(fd, &rset)) em(3, "descriptor not ready for read");
	if (!FD_ISSET(fd, &wset)) em(4, "descriptor not ready for write");

	exit(errct);
}
