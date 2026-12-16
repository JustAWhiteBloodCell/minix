/*
 * Send a known number of messages to PM: call getpid(2) N times. Each call
 * is one sendrec to PM with the message type PM_GETPID.
 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	int i, n = argc > 1 ? atoi(argv[1]) : 1000;

	for (i = 0; i < n; i++)
		(void)getpid();
	return 0;
}
