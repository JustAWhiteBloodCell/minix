/*
 * Check that a new thread of a system service has its TLS base at its
 * first instruction.
 *
 * The service has the kernel as scheduler. It makes NROUNDS times BURST
 * threads at the same time. The first action of each thread is to read
 * the TCB self pointer at %fs:0 (%gs:0 on i386). The leader waits until
 * the threads of a round end.
 *
 * Root cause of the failure: PM started a new thread with sys_exec(),
 * and then set its TLS base with sys_settls(). sys_exec() clears the TLS
 * base and makes the thread runnable. A thread of a service that the
 * kernel schedules has a quantum from sys_fork(), thus an idle CPU that
 * polls for work ran the thread between the two kernel calls. The thread
 * read %fs:0 with a TLS base of 0 and got SIGSEGV (VM: "pagefault: SIGSEGV
 * bad addr 0x0"). The service stopped, and a VFS request of a thread
 * stayed open (svc_vfsfirst did not end). The fix: sys_exec() takes the
 * TLS base, so the kernel sets it before the thread can run.
 *
 * The service writes "ok" or the failures to the file that its first
 * argument gives. Then it waits until RS stops it. If a thread gets
 * SIGSEGV, the service stops without a result.
 */
#include <minix/drivers.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define NROUNDS		300
#define BURST		8
#define LIMIT_S		5	/* seconds for the threads of one round */

static volatile int done;
static volatile int bad;

static uintptr_t tcb_self(void)
{
	uintptr_t p;

#if defined(__x86_64__)
	__asm volatile("movq %%fs:0, %0" : "=r" (p));
#elif defined(__i386__)
	__asm volatile("movl %%gs:0, %0" : "=r" (p));
#else
	p = 1;
#endif
	return p;
}

static void *thread_main(void *arg)
{
	/* Read the TLS first: no call before it may touch the TLS. */
	if (tcb_self() == 0)
		__sync_fetch_and_add(&bad, 1);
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
			    "FAIL: round %d: %d of %d new threads did not end "
			    "in %d s\n", i, BURST - done, BURST, LIMIT_S);
			break;
		}
		for (j = 0; j < BURST; j++)
			(void) pthread_join(tid[j], NULL);
	}
	if (bad != 0 && strcmp(result, "ok\n") == 0)
		snprintf(result, sizeof(result),
		    "FAIL: %d new threads read a TCB self pointer of 0\n", bad);
	write(out_fd, result, strlen(result));
	close(out_fd);
	for (;;)
		sef_receive_status(ANY, &m, &status);
}
