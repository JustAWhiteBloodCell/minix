/*
 * Make N getpid(2) calls, for a measurement of the cost of a system call
 * on the host. Usage: syscalls N
 */
#include <stdlib.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	long i, n;

	n = argc > 1 ? atol(argv[1]) : 0;
	for (i = 0; i < n; i++)
		(void)getpid();
	return 0;
}
