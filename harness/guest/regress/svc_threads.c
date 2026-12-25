/*
 * A system service can have many threads at the same time. The kernel
 * gives each thread of a system process a privilege structure of its own
 * (a copy of the privileges of the process). The table of privilege
 * structures had 64 entries for the boot processes, the services and all
 * their threads, thus a driver with a few work queues (LinuxKPI) got
 * EAGAIN from pthread_create().
 *
 * The service starts NTHREADS threads (or the number of its optional second
 * argument) that all wait on a barrier, and writes "ok" or a "FAIL:" line to
 * the file of its first argument.
 */
#include <minix/drivers.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NTHREADS	100

static pthread_barrier_t barrier;

static void *
waiter(void *arg)
{

	pthread_barrier_wait(&barrier);
	return NULL;
}

static int
init(int type, sef_init_info_t *info)
{

	return OK;
}

int
main(int argc, char **argv)
{
	static pthread_t tids[NTHREADS];
	char line[80];
	int fd, i, n, r = 0;

	sef_setcb_init_fresh(init);
	sef_startup();
	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_TRUNC)) < 0)
		return 1;
	n = argc > 2 ? atoi(argv[2]) : NTHREADS;
	if (n < 1 || n > NTHREADS)
		n = NTHREADS;
	pthread_barrier_init(&barrier, NULL, n + 1);
	for (i = 0; i < n; i++)
		if ((r = pthread_create(&tids[i], NULL, waiter, NULL)) != 0)
			break;
	if (i < n) {
		snprintf(line, sizeof(line), "FAIL: pthread_create of thread "
		    "%d gives %s\n", i + 1, strerror(r));
		write(fd, line, strlen(line));
		/* The threads that started wait on the barrier. */
		return 1;
	}
	pthread_barrier_wait(&barrier);
	for (i = 0; i < n; i++)
		pthread_join(tids[i], NULL);
	snprintf(line, sizeof(line), "ok: %d threads\n", n);
	write(fd, line, strlen(line));
	close(fd);
	for (;;) {
		message m;
		int ipc_status;

		if (sef_receive_status(ANY, &m, &ipc_status) != OK)
			continue;
	}
}
