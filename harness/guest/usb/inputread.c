/*
 * inputread: print the input events of input devices, one line for each
 * event: "DEVICE page CODE value VALUE flags FLAGS ms TIME". TIME is the
 * time of the read in milliseconds of CLOCK_MONOTONIC.
 *
 * Usage: inputread SECONDS DEVICE...
 *
 * The usb suite starts it on a node, sends key presses and pointer motion
 * to the USB devices of QEMU, and compares the lines with the events that
 * it sent. The program ends after SECONDS seconds.
 */

#define _MINIX_SYSTEM 1

#include <sys/types.h>
#include <sys/select.h>
#include <minix/input.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_DEVS 8

static void
timeout(int sig)
{
	(void)sig;
	printf("END\n");
	exit(0);
}

int
main(int argc, char **argv)
{
	int fds[MAX_DEVS], n, i, maxfd = -1;
	struct input_event ev;
	struct timespec ts;
	fd_set set;

	if (argc < 3 || argc - 2 > MAX_DEVS) {
		fprintf(stderr, "usage: inputread SECONDS DEVICE...\n");
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	n = argc - 2;
	for (i = 0; i < n; i++) {
		if ((fds[i] = open(argv[2 + i], O_RDONLY)) < 0) {
			printf("FAIL: open %s: %s\n", argv[2 + i],
			    strerror(errno));
			return 1;
		}
		if (fds[i] > maxfd)
			maxfd = fds[i];
	}
	signal(SIGALRM, timeout);
	alarm(atoi(argv[1]));
	printf("READY\n");

	for (;;) {
		FD_ZERO(&set);
		for (i = 0; i < n; i++)
			FD_SET(fds[i], &set);
		if (select(maxfd + 1, &set, NULL, NULL, NULL) < 0) {
			if (errno == EINTR)
				continue;
			printf("FAIL: select: %s\n", strerror(errno));
			return 1;
		}
		for (i = 0; i < n; i++) {
			if (!FD_ISSET(fds[i], &set))
				continue;
			if (read(fds[i], &ev, sizeof(ev)) != sizeof(ev))
				continue;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			printf("%s page %u code %u value %d flags %u ms %lld\n",
			    argv[2 + i], ev.page, ev.code, ev.value,
			    ev.flags, (long long)ts.tv_sec * 1000 +
			    ts.tv_nsec / 1000000);
		}
	}
}
