/*
 * A signal that a process sends to itself directly after EV_ADD of
 * EVFILT_SIGNAL counts in the kqueue.
 *
 * VFS keeps the kqueues and PM makes the signals: VFS tells PM which signals
 * a process watches. PM has more than one thread, thus a kill(2) that comes
 * after the kevent(2) can overtake the message of VFS when VFS does not wait
 * until PM has the set. PM then does not tell VFS about the signal, and the
 * event does not come.
 *
 * Other processes keep the CPUs busy, so that a PM thread that has the message
 * of VFS does not always run at once.
 */
#include <sys/types.h>
#include <sys/event.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define ROUNDS	3000
#define LOADS	8

static pid_t loads[LOADS];

static void stop_loads(void)
{
	int i;

	for (i = 0; i < LOADS; i++)
		if (loads[i] > 0)
			kill(loads[i], SIGKILL);
}

static void on_alarm(int sig)
{
	(void)sig;
	stop_loads();
	write(1, "FAIL: time limit\n", 17);
	_exit(1);
}

int main(void)
{
	struct kevent change, ev;
	struct timespec wait = { 0, 200000000 };
	int i, kq, lost = 0, wrong = 0;

	signal(SIGALRM, on_alarm);
	alarm(100);
	signal(SIGUSR1, SIG_IGN);

	for (i = 0; i < LOADS; i++) {
		if ((loads[i] = fork()) == 0) {
			alarm(110);
			signal(SIGALRM, SIG_DFL);
			for (;;)
				(void)getppid();
		}
	}
	if ((kq = kqueue()) < 0) {
		perror("FAIL: kqueue");
		stop_loads();
		return 1;
	}
	for (i = 0; i < ROUNDS && lost < 20; i++) {
		EV_SET(&change, SIGUSR1, EVFILT_SIGNAL, EV_ADD, 0, 0, 0);
		if (kevent(kq, &change, 1, NULL, 0, NULL) != 0) {
			perror("FAIL: EV_ADD");
			stop_loads();
			return 1;
		}
		kill(getpid(), SIGUSR1);
		if (kevent(kq, NULL, 0, &ev, 1, &wait) != 1)
			lost++;
		else if (ev.ident != SIGUSR1 || ev.data != 1)
			wrong++;
		EV_SET(&change, SIGUSR1, EVFILT_SIGNAL, EV_DELETE, 0, 0, 0);
		kevent(kq, &change, 1, NULL, 0, NULL);
	}
	stop_loads();
	while (wait4(-1, NULL, 0, NULL) > 0)
		;
	printf("%d rounds: %d signals not counted, %d wrong counts\n", i, lost,
	    wrong);
	if (lost || wrong)
		printf("FAIL: a signal directly after EV_ADD does not count\n");
	return lost || wrong;
}
