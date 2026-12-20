/*
 * Check that a taskqueue(9) with many threads does not fill the process
 * table of MINIX-CS.
 *
 * Root cause: LinuxKPI makes a thread for each unit of max_active of a
 * workqueue (alloc_workqueue()), and i915 gives 512 for "i915_flip". Each
 * thread of the FreeBSD driver shim is a POSIX thread, which uses a
 * process slot (NR_PROCS, 256 for all of the system). On a NUC, i915
 * filled the process table ("PM: warning, process table is full"), and
 * its interrupt thread could not start.
 *
 * The shim runs at most max(mp_ncpus, 4) threads of a taskqueue and
 * defers the others until taskqueue_free(). The check starts a taskqueue
 * with more threads than there are process slots. Then fork() must work,
 * the tasks must run, and taskqueue_free() must end (the deferred threads
 * start and exit).
 *
 * The program is FreeBSD kernel code. Compile it with the flags of
 * FreeBSD code (FBSDKPI_CC in harness/mxh/suites.py) and link it with
 * -lfbsdkpi -lpthread.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/priority.h>
#include <sys/taskqueue.h>

#include <fbsdkpi.h>

/* The functions of the C library that the check uses. */
int fork(void);
int waitpid(int, int *, int);
void _exit(int) __dead2;
unsigned int alarm(unsigned int);

#define	THREADS		400	/* more than NR_PROCS */
#define	TASKS		64

static struct taskqueue *tq;
static struct task tasks[TASKS];
static struct mtx done_mtx;
static int done;
static int failures;

#define	FAIL(...) do {							\
	printf("FAIL: " __VA_ARGS__);					\
	failures++;							\
} while (0)

static void
task_func(void *arg __unused, int pending __unused)
{

	mtx_lock(&done_mtx);
	done++;
	wakeup(&done);
	mtx_unlock(&done_mtx);
}

int main(void);

int
main(void)
{
	int error, i, pid, status;

	alarm(15);
	fbsdkpi_init();
	mtx_init(&done_mtx, "done", NULL, MTX_DEF);

	tq = taskqueue_create("tqthreads", M_WAITOK,
	    taskqueue_thread_enqueue, &tq);
	error = taskqueue_start_threads(&tq, THREADS, PWAIT, "tqthreads");
	if (error != 0)
		FAIL("taskqueue_start_threads gives %d\n", error);

	/* The process table must have a free slot. */
	if ((pid = fork()) < 0)
		FAIL("fork fails: the threads filled the process table\n");
	else if (pid == 0)
		_exit(0);
	else if (waitpid(pid, &status, 0) != pid || status != 0)
		FAIL("waitpid: status 0x%x\n", status);

	for (i = 0; i < TASKS; i++) {
		TASK_INIT(&tasks[i], 0, task_func, NULL);
		taskqueue_enqueue(tq, &tasks[i]);
	}
	mtx_lock(&done_mtx);
	while (done < TASKS) {
		if (mtx_sleep(&done, &done_mtx, 0, "tasks", 10 * hz) != 0)
			break;
	}
	mtx_unlock(&done_mtx);
	if (done != TASKS)
		FAIL("%d of %d tasks ran\n", done, TASKS);

	/* The program stops at the alarm if a deferred thread does not exit. */
	taskqueue_free(tq);

	printf("%s: %d failures\n", failures ? "FAIL" : "ok", failures);
	return (failures != 0);
}
