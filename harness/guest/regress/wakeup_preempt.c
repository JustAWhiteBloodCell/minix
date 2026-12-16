/*
 * Check that a process that wakes up preempts a process with a lower priority.
 * Child processes use the CPU all the time; the scheduler gives them a lower
 * priority. The parent sleeps 20 ms at a time. On SMP, another CPU can make the
 * parent runnable. Then that CPU must tell the CPU of the parent to schedule.
 * Else the parent waits until a child uses all of its quantum.
 */
#include <sys/time.h>
#include <sys/wait.h>

#include <signal.h>
#include <stdio.h>
#include <unistd.h>

#define CHILDREN	3
#define LOOPS		50
#define SLEEP_MS	20
#define MAX_AVG_MS	100

int
main(void)
{
	struct timeval start, end;
	pid_t pids[CHILDREN];
	long ms;
	int i;

	for (i = 0; i < CHILDREN; i++)
		if ((pids[i] = fork()) == 0)
			for (;;)
				;
	sleep(2);	/* the scheduler lowers the priority of the children */
	gettimeofday(&start, NULL);
	for (i = 0; i < LOOPS; i++)
		usleep(SLEEP_MS * 1000);
	gettimeofday(&end, NULL);
	for (i = 0; i < CHILDREN; i++) {
		kill(pids[i], SIGKILL);
		waitpid(pids[i], NULL, 0);
	}
	ms = (end.tv_sec - start.tv_sec) * 1000 +
	    (end.tv_usec - start.tv_usec) / 1000;
	printf("%s  a process that wakes up preempts a process with a lower "
	    "priority (%ld ms for each %d ms sleep)\n",
	    ms / LOOPS <= MAX_AVG_MS ? "PASS" : "FAIL", ms / LOOPS, SLEEP_MS);
	return ms / LOOPS > MAX_AVG_MS;
}
