/*
 * Check that fork() stops the writes of the other threads of the parent to
 * the pages that the child gets.
 *
 * fork() makes the pages of the parent read-only, and the child shares
 * them (copy on write). VM changes the page table of the parent. A thread
 * of the parent that runs on another CPU can keep a writable TLB entry for
 * a page. If the kernel does not flush the TLB of that CPU, the thread
 * writes into the page of the child.
 *
 * A thread increments a counter all the time. The parent forks, and the
 * child reads the counter two times with a pause between. The two values
 * must be equal. The check is meaningful only when the thread and the
 * child run on different CPUs (3 CPUs or more): a CPU loads its page table
 * again when it changes from the thread to the child.
 */
#include <sys/lwpctl.h>
#include <sys/wait.h>

#include <lwp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define ROUNDS		20
#define PAUSE_US	50000

/* The counter has its own page. */
static volatile unsigned long counter __attribute__((aligned(4096)));
static volatile int stop;
static volatile int thread_cpu = -1;

static void *writer(void *arg)
{
	struct lwpctl *ctl;

	(void) arg;
	_lwp_ctl(LWPCTL_FEATURE_CURCPU, &ctl);
	while (!stop) {
		counter++;
		thread_cpu = ctl->lc_curcpu;
	}
	return NULL;
}

/* Fork; the child reports the CPU it ran on and if the counter changed. */
static int fork_once(int *child_cpu, int *changed)
{
	int fds[2], status, msg[2];
	pid_t pid;

	if (pipe(fds) < 0)
		return -1;
	if ((pid = fork()) < 0)
		return -1;
	if (pid == 0) {
		struct lwpctl *ctl;
		unsigned long first, second;

		_lwp_ctl(LWPCTL_FEATURE_CURCPU, &ctl);
		first = counter;
		usleep(PAUSE_US);
		second = counter;
		msg[0] = ctl->lc_curcpu;
		msg[1] = first != second;
		write(fds[1], msg, sizeof(msg));
		_exit(0);
	}
	close(fds[1]);
	if (read(fds[0], msg, sizeof(msg)) != sizeof(msg))
		return -1;
	close(fds[0]);
	if (waitpid(pid, &status, 0) != pid)
		return -1;
	*child_cpu = msg[0];
	*changed = msg[1];
	return 0;
}

int
main(void)
{
	pthread_t t;
	int i, child_cpu, changed, tested = 0, failed = 0;
	long ncpu = sysconf(_SC_NPROCESSORS_ONLN);

	if (pthread_create(&t, NULL, writer, NULL) != 0) {
		printf("FAIL  pthread_create\n");
		return 1;
	}
	while (counter == 0)
		;
	for (i = 0; i < ROUNDS; i++) {
		if (fork_once(&child_cpu, &changed) < 0) {
			printf("FAIL  fork round %d\n", i);
			return 1;
		}
		if (child_cpu != thread_cpu)
			tested++;
		if (changed) {
			failed++;
			printf("round %d: the child saw writes of the thread "
			    "(thread on CPU %d, child on CPU %d)\n",
			    i, thread_cpu, child_cpu);
		}
	}
	stop = 1;
	pthread_join(t, NULL);

	printf("%ld CPUs, %d of %d rounds with the thread and the child on "
	    "different CPUs\n", ncpu, tested, ROUNDS);
	printf("%s  the child of fork() does not see the writes of another "
	    "thread of the parent\n", failed ? "FAIL" : "PASS");
	return failed != 0;
}
