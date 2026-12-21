/*
 * Check that the time-outs that VFS keeps end in time: the time-out of
 * select() and the timer of kevent() (EVFILT_TIMER), also when several
 * processes wait at the same time.
 *
 * Root cause: a worker thread of VFS sets the alarm of VFS with
 * sys_setalarm(). Each thread of a system service has a privilege
 * structure of its own, thus an alarm of its own. The kernel sent the
 * alarm notification to the worker, which does not receive messages, and
 * VFS did not end the time-out. The alarm of a thread of a LEADER_IPC
 * service is the alarm of the leader.
 */
#include <sys/types.h>
#include <sys/event.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define NPROC	4

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int check_select(int i)
{
	struct timeval tv = { 0, 100000 + 50000 * i };
	double t0 = now(), dt;
	int r;

	r = select(0, NULL, NULL, NULL, &tv);
	dt = now() - t0;
	if (r != 0) {
		printf("FAIL: select %d: result %d, not 0\n", i, r);
		return 1;
	}
	if (dt > 2.0) {
		printf("FAIL: select %d: time-out of %ld ms took %.2f s\n", i,
		    (long)(100 + 50 * i), dt);
		return 1;
	}
	return 0;
}

static int check_kevent(int i)
{
	struct kevent kev, out;
	struct timespec ts = { 5, 0 };
	double t0, dt;
	int kq, r;

	if ((kq = kqueue()) < 0) {
		printf("FAIL: kqueue %d\n", i);
		return 1;
	}
	EV_SET(&kev, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, 0, 100 + 50 * i,
	    0);
	t0 = now();
	r = kevent(kq, &kev, 1, &out, 1, &ts);
	dt = now() - t0;
	close(kq);
	if (r != 1 || out.filter != EVFILT_TIMER) {
		printf("FAIL: kevent %d: result %d, not one timer event\n", i,
		    r);
		return 1;
	}
	if (dt > 2.0) {
		printf("FAIL: kevent %d: timer of %d ms took %.2f s\n", i,
		    100 + 50 * i, dt);
		return 1;
	}
	return 0;
}

int main(void)
{
	pid_t pids[NPROC];
	int i, st, fail = 0;

	for (i = 0; i < NPROC; i++) {
		if ((pids[i] = fork()) < 0) {
			printf("FAIL: fork\n");
			return 1;
		}
		if (pids[i] == 0) {
			/* A time-out that does not end stops the child. */
			alarm(10);
			_exit(check_select(i) | check_kevent(i));
		}
	}
	for (i = 0; i < NPROC; i++) {
		if (waitpid(pids[i], &st, 0) != pids[i]) {
			printf("FAIL: waitpid %d\n", i);
			fail = 1;
		} else if (WIFSIGNALED(st)) {
			printf("FAIL: child %d: time-out did not end "
			    "(signal %d)\n", i, WTERMSIG(st));
			fail = 1;
		} else if (WEXITSTATUS(st) != 0)
			fail = 1;
	}
	if (!fail)
		printf("PASS: select and kevent time-outs end in time\n");
	return fail;
}
