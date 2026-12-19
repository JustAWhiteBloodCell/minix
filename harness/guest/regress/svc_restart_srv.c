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
 * A crash in a thread (not the main thread) must also stop the service. A
 * thread of a system service has the signal manager of the service (RS),
 * but RS knows only the endpoint of the process. Root cause of the
 * failure: RS ignored the SIGSEGV of the thread endpoint as a spurious
 * signal, the kernel let the thread run again, and the thread made the same
 * page fault again and again. The kernel must give a lethal signal of a
 * thread of a system process to its process.
 *
 * The first instance (the file is empty) starts NTHREADS threads that wait
 * for messages, writes "crash" to the file that its first argument gives,
 * and writes to address 0. The second instance starts the threads, writes
 * "thread crash", and one of its threads writes to address 0. The third
 * instance starts the threads again and writes "restart ok". Then it waits
 * until RS stops it.
 */
#include <minix/drivers.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define NTHREADS	4

static volatile int started;
static volatile int crash_thread;	/* a thread writes to address 0 */

static void *thread_main(void *arg)
{
	message m;
	int status;

	__atomic_add_fetch(&started, 1, __ATOMIC_SEQ_CST);
	while (crash_thread)
		*(volatile int *)0 = 1;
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
	int fd, i, instance, r, status;
	ssize_t n;

	sef_setcb_init_fresh(sef_cb_init);
	sef_setcb_init_restart(sef_cb_init);
	sef_startup();

	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_APPEND)) < 0)
		return 1;
	/* The lines in the file tell which instance this is. */
	instance = 1;
	if ((r = open(argv[1], O_RDONLY)) >= 0) {
		while ((n = read(r, buf, sizeof(buf))) > 0)
			for (i = 0; i < n; i++)
				instance += (buf[i] == '\n');
		close(r);
	}
	if (instance == 2) {
		say(fd, "thread crash\n");
		crash_thread = 1;
	}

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

	if (instance == 1) {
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
