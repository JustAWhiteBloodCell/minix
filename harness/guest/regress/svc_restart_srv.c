/*
 * A test service for the restart of a system service that has POSIX
 * threads. A driver host (docs/device-model.md) has threads, and RS must
 * restart it when a driver in it crashes.
 *
 * Root cause of the failure: RS restarts a crashed service by a live update
 * into a replica: the kernel and VM swap the slots of the two processes.
 * The thread slots of the crashed process do not move with the swap, and
 * VM moved the thread count (vm_threads) of the process to the slot of the
 * replica. When the crashed process exited, VM found a process with threads
 * at VM_EXIT and called panic(), and the system stopped. VM must refuse to
 * swap a process that has threads, and RS must then stop all instances of
 * the service and start it again with a new endpoint.
 *
 * The first instance (the file is empty) starts NTHREADS threads that wait for messages, writes
 * "crash" to the file that its first argument gives, and writes to address
 * 0. The next instance starts NTHREADS threads again and writes
 * "restart ok". Then it waits until RS stops it.
 */
#include <minix/drivers.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define NTHREADS	4

static volatile int started;

static void *thread_main(void *arg)
{
	message m;
	int status;

	__atomic_add_fetch(&started, 1, __ATOMIC_SEQ_CST);
	for (;;)
		sef_receive_status(ANY, &m, &status);
	return NULL;
}

static int sef_cb_init(int type, sef_init_info_t *info)
{
	return OK;
}

static void say(int fd, const char *s)
{
	write(fd, s, strlen(s));
}

int main(int argc, char **argv)
{
	pthread_t tid;
	message m;
	char buf[64];
	int fd, first, i, r, status;

	sef_setcb_init_fresh(sef_cb_init);
	sef_setcb_init_restart(sef_cb_init);
	sef_startup();

	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_APPEND)) < 0)
		return 1;
	/* The file is empty only for the first instance. */
	first = (lseek(fd, 0, SEEK_END) == 0);

	for (i = 0; i < NTHREADS; i++) {
		if ((r = pthread_create(&tid, NULL, thread_main, NULL)) != 0) {
			snprintf(buf, sizeof(buf),
			    "FAIL: pthread_create gives %d\n", r);
			say(fd, buf);
			break;
		}
	}
	while (i == NTHREADS && started < NTHREADS)
		sched_yield();

	if (first) {
		say(fd, "crash\n");
		close(fd);
		*(volatile int *)0 = 1;
	}
	if (i == NTHREADS)
		say(fd, "restart ok\n");
	close(fd);

	for (;;)
		sef_receive_status(ANY, &m, &status);
}
