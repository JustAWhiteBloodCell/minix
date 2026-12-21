/*
 * Check that VFS serves the calls of a system service with a high priority
 * also when the service keeps its CPU busy.
 *
 * The service runs with priority 3 on the CPU of VFS (CPU 0), above VFS
 * (priority 5). NTHREADS threads of the service call write(2) at the same
 * time, and the leader calls sched_yield(2) until the threads end. A
 * SENDREC gives the priority of the caller to the server (a donation), thus
 * VFS serves the threads before the leader runs again.
 *
 * Root cause of the failure: the workers of VFS are threads with endpoints
 * of their own (docs/service-threads.md), and the donation went only to the
 * worker that received the call. That worker then waited for the VFS lock,
 * and the worker that held the lock ran with priority 5: the leader took
 * all the CPU time, and VFS did not end the calls. The threads of a
 * LEADER_IPC service must share the donations.
 *
 * The service writes "ok" or the failures to the file that its first
 * argument gives. Then it waits until RS stops it.
 */
#include <minix/drivers.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define NTHREADS	8
#define NWRITES		200
#define LIMIT_S		10	/* seconds until the leader stops to wait */

static int null_fd;
static volatile int done;
static volatile int errors;

static void *thread_main(void *arg)
{
	char c = 'x';
	int i;

	for (i = 0; i < NWRITES; i++)
		if (write(null_fd, &c, 1) != 1)
			__sync_fetch_and_add(&errors, 1);
	__sync_fetch_and_add(&done, 1);
	return NULL;
}

static int sef_cb_init(int type, sef_init_info_t *info)
{
	return OK;
}

int main(int argc, char **argv)
{
	pthread_t tid[NTHREADS];
	clock_t start, now, realtime;
	time_t boottime;
	char result[160];
	message m;
	int i, r, out_fd, status, started;

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();

	if (argc < 2 || (out_fd = open(argv[1], O_WRONLY | O_TRUNC)) < 0)
		return 1;
	if ((null_fd = open("/dev/null", O_WRONLY)) < 0) {
		snprintf(result, sizeof(result), "FAIL: open gives errno %d\n",
		    errno);
		write(out_fd, result, strlen(result));
		goto wait;
	}

	started = 0;
	for (i = 0; i < NTHREADS; i++)
		if (pthread_create(&tid[i], NULL, thread_main, NULL) == 0)
			started++;

	(void) getuptime(&start, &realtime, &boottime);
	do {
		sched_yield();
		(void) getuptime(&now, &realtime, &boottime);
	} while (done < started && now - start < LIMIT_S * sys_hz());

	if (started != NTHREADS)
		snprintf(result, sizeof(result),
		    "FAIL: %d of %d threads started\n", started, NTHREADS);
	else if (done < started)
		snprintf(result, sizeof(result),
		    "FAIL: %d of %d threads ended their write(2) calls in %d "
		    "s: VFS did not get the priority of the callers\n", done,
		    started, LIMIT_S);
	else if (errors != 0)
		snprintf(result, sizeof(result),
		    "FAIL: %d write(2) calls failed\n", errors);
	else
		strcpy(result, "ok\n");
	write(out_fd, result, strlen(result));
	close(out_fd);

wait:
	for (;;)
		sef_receive_status(ANY, &m, &status);
}
