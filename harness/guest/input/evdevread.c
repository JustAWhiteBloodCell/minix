/*
 * evdevread: print the events of evdev devices for some seconds.
 *
 * Usage: evdevread SECONDS DEVICE...
 *
 * The program writes "ready" when it has opened the devices, then a line
 * for each event: "event4 type 2 code 0 value 10". The harness sends input
 * through QMP and compares the lines (harness/mxh/suites.py).
 */
#include <sys/select.h>
#include <sys/time.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <linux/input.h>

#define MAXDEV 8

int
main(int argc, char *argv[])
{
	struct input_event ev[16];
	struct timeval tv;
	const char *name[MAXDEV];
	int fd[MAXDEV], ndev, i, j, maxfd, seconds;
	time_t end;
	fd_set set;
	ssize_t n;

	if (argc < 3 || argc - 2 > MAXDEV) {
		fprintf(stderr, "usage: evdevread SECONDS DEVICE...\n");
		return 2;
	}
	seconds = atoi(argv[1]);
	alarm(seconds + 5);
	ndev = argc - 2;
	maxfd = -1;
	for (i = 0; i < ndev; i++) {
		if ((fd[i] = open(argv[i + 2], O_RDONLY | O_NONBLOCK)) < 0) {
			printf("open %s: %s\n", argv[i + 2], strerror(errno));
			return 1;
		}
		name[i] = strrchr(argv[i + 2], '/') ? strrchr(argv[i + 2], '/') + 1 :
		    argv[i + 2];
		if (fd[i] > maxfd)
			maxfd = fd[i];
	}
	printf("ready\n");
	fflush(stdout);

	end = time(NULL) + seconds;
	while (time(NULL) < end) {
		FD_ZERO(&set);
		for (i = 0; i < ndev; i++)
			FD_SET(fd[i], &set);
		tv.tv_sec = 1;
		tv.tv_usec = 0;
		if (select(maxfd + 1, &set, NULL, NULL, &tv) <= 0)
			continue;
		for (i = 0; i < ndev; i++) {
			if (!FD_ISSET(fd[i], &set))
				continue;
			if ((n = read(fd[i], ev, sizeof(ev))) < 0) {
				if (errno != EAGAIN)
					printf("read %s: %s\n", name[i],
					    strerror(errno));
				continue;
			}
			for (j = 0; j < n / (ssize_t)sizeof(ev[0]); j++)
				printf("%s type %d code %d value %d\n", name[i],
				    ev[j].type, ev[j].code, ev[j].value);
			fflush(stdout);
		}
	}
	return 0;
}
