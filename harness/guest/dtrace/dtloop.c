/*
 * Send a known number of messages to PM: call getpid(2) N times. Each call
 * is one sendrec to PM with the message type PM_GETPID.
 *
 * The kernel puts the records of the probes in a ring for each CPU
 * (DTK_RING_SIZE) and drops the records that find it full. One call can make
 * 2 records in less than 2 us, thus the calls can fill the ring before the
 * dtrace driver runs. The program sleeps after each BURST calls, so that the
 * driver reads the ring: then each call has its record.
 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define BURST		100	/* calls: 1/5 of the ring */
#define BURST_SLEEP	5000	/* microseconds */

int
main(int argc, char **argv)
{
	int i, n = argc > 1 ? atoi(argv[1]) : 1000;

	for (i = 1; i <= n; i++) {
		(void)getpid();
		if (i % BURST == 0)
			usleep(BURST_SLEEP);
	}
	return 0;
}
