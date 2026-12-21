/*
 * Check that the first call of a new thread of a system service to VFS gets
 * a reply.
 *
 * The service has the kernel as scheduler. It makes NROUNDS times BURST
 * threads at the same time. The first action of each thread is a write(2)
 * to /dev/null. The leader waits until the threads of a round end their
 * calls.
 *
 * Root cause of the failure: PM set the registers of a new thread with
 * sys_exec() in do_thread_create(), before VFS knew the thread (the reply
 * to VFS_PM_THREAD). A thread of a service that the kernel schedules has a
 * quantum from sys_fork(), thus it ran at once, on its own CPU. VFS
 * ignored a request from an endpoint that it did not know ("VFS: ignoring
 * request from ...: NONE endpoint"), and the thread waited for the reply
 * for ever. A driver reply for a thread that VFS did not know yet was also
 * lost ("VFS: proc ... not blocked on 3").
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

#define NROUNDS		150
#define BURST		8
#define LIMIT_S		5	/* seconds for the call of one thread */

static int null_fd;
static volatile int done;
static volatile int errors;

static void *thread_main(void *arg)
{
	char c = 'x';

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
	pthread_t tid[BURST];
	clock_t start, now, realtime;
	time_t boottime;
	char result[160];
	message m;
	int i, j, out_fd, status;

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();

	if (argc < 2 || (out_fd = open(argv[1], O_WRONLY | O_TRUNC)) < 0)
		return 1;
	strcpy(result, "ok\n");
	if ((null_fd = open("/dev/null", O_WRONLY)) < 0) {
		snprintf(result, sizeof(result), "FAIL: open gives errno %d\n",
		    errno);
		goto out;
	}

	for (i = 0; i < NROUNDS; i++) {
		done = 0;
		for (j = 0; j < BURST; j++)
			if (pthread_create(&tid[j], NULL, thread_main,
			    NULL) != 0)
				break;
		if (j < BURST) {
			snprintf(result, sizeof(result),
			    "FAIL: pthread_create failed in round %d\n", i);
			break;
		}
		(void) getuptime(&start, &realtime, &boottime);
		do {
			sched_yield();
			(void) getuptime(&now, &realtime, &boottime);
		} while (done < BURST && now - start < LIMIT_S * sys_hz());
		if (done < BURST) {
			snprintf(result, sizeof(result),
			    "FAIL: round %d: %d of %d new threads got no reply "
			    "to their first call to VFS in %d s\n", i,
			    BURST - done, BURST, LIMIT_S);
			break;
		}
		for (j = 0; j < BURST; j++)
			(void) pthread_join(tid[j], NULL);
	}
	if (errors != 0 && strcmp(result, "ok\n") == 0)
		snprintf(result, sizeof(result),
		    "FAIL: %d write(2) calls failed\n", errors);
out:
	write(out_fd, result, strlen(result));
	close(out_fd);
	for (;;)
		sef_receive_status(ANY, &m, &status);
}
