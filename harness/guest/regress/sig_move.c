/*
 * Check that PM can stop and start processes for signals while the
 * scheduler moves them between CPUs.
 *
 * The program starts busy child processes and sends signals to them
 * without a pause (SIGUSR1, SIGSTOP and SIGCONT). For each signal PM
 * stops the child with SYS_RUNCTL (RTS_PROC_STOP) and starts it again.
 * The children change their load now and then, thus SCHED moves busy
 * children to other CPUs (balance_queues(), sched_proc()).
 *
 * Root cause of an issue: sched_proc() stopped a child on a different CPU
 * with RTS_PROC_STOP too, and smp_schedule_sync() released the big kernel
 * lock while it waited for that CPU. In that time PM started the child,
 * and the kernel panicked (smp.c "RTS_ISSET(p, RTS_PROC_STOP)"), or
 * sched_proc() started a child that PM had stopped in that time, and the
 * kernel panicked in do_runctl() ("RTS_ISSET(rp, RTS_PROC_STOP)"). The
 * kernel now stops a process for a move with a flag of its own,
 * RTS_CPU_STOP.
 *
 * The race is rare: on 4 CPUs the panic came after approximately 4 minutes.
 * The stress suite runs this check for SECONDS (the default is 15).
 *
 * Usage: sig_move [SECONDS]
 */
#include <sys/types.h>
#include <sys/wait.h>
#include <err.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define NCHILD		12
#define SLEEP_US	2000	/* a pause of a child, to change the load */

static void
on_signal(int sig)
{
	(void)sig;
}

static void
child(int i, int seconds)
{
	volatile unsigned long n = 0;

	alarm(seconds + 30);
	for (;;) {
		n++;
		/* Each child pauses at different times. */
		if ((n & 0xfffff) == 0 && (n >> 20) % 7 == (unsigned long)i % 7)
			usleep(SLEEP_US);
	}
}

int
main(int argc, char **argv)
{
	pid_t kid[NCHILD];
	int i, seconds = argc > 1 ? atoi(argv[1]) : 15;
	long sent = 0;
	time_t end;

	if (signal(SIGUSR1, on_signal) == SIG_ERR)
		err(1, "signal");
	for (i = 0; i < NCHILD; i++) {
		if ((kid[i] = fork()) == -1)
			err(1, "fork");
		if (kid[i] == 0)
			child(i, seconds);
	}
	alarm(seconds + 60);
	end = time(NULL) + seconds;
	while (time(NULL) < end) {
		for (i = 0; i < NCHILD; i++, sent++) {
			if (kill(kid[i], (sent & 7) == 0 ? SIGSTOP :
			    (sent & 7) == 1 ? SIGCONT : SIGUSR1) != 0) {
				printf("FAIL: kill: child %d ended\n", i);
				return 1;
			}
		}
	}
	for (i = 0; i < NCHILD; i++) {
		kill(kid[i], SIGCONT);
		kill(kid[i], SIGKILL);
	}
	while (wait(NULL) > 0)
		;
	printf("ok: %ld signals to %d busy processes in %d s\n", sent, NCHILD,
	    seconds);
	return 0;
}
