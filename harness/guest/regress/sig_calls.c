/*
 * Check that signals do not break the calls to PM that they come during.
 *
 * Senders send SIGUSR1 to NWORKERS processes all the time. The workers make
 * short calls to PM and examine each result; the end of each handler is a
 * sigreturn(2), also a call to PM. A sender sends the next signal to a worker
 * when the worker has made calls after the last one: the signal then comes
 * during the calls of the worker. Without this wait, a signal is always pending
 * when a handler ends (a kill(2) costs much less than a caught signal), and the
 * worker makes no calls of its own: on a computer with 8 CPUs, one worker made
 * 0 calls in 10 seconds. Two other processes send SIGUSR2 to each other: each
 * waits for the signal in sigsuspend(2), thus a signal that gets lost stops the
 * two for ever. After RUN_S seconds, each process must have made progress and
 * each worker must have caught signals.
 *
 * The failure that this check looks for: PM has threads (docs/pm-threads.md). A
 * thread can have received a call of a process that it has not handled yet, when
 * another thread makes a signal frame for that process. The process then runs
 * its handler while the call is not done: the result of the call goes to the
 * wrong place, or a sigreturn(2) writes the old registers over the new frame. PM
 * must delay the signal until the process has the reply.
 */
#include <sys/mman.h>
#include <sys/wait.h>
#include <err.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NWORKERS	3
#define NSENDERS	2
#define NPROCS		(NWORKERS + NSENDERS + 2)
#define RUN_S		10
#define LIMIT_S		(RUN_S + 20)

static struct shared {
	volatile int	stop;
	volatile long	calls[NPROCS];		/* good calls, or waits */
	volatile long	signals[NPROCS];
	volatile long	errors[NPROCS];
	volatile pid_t	pids[NPROCS];
} *sh;
static int self;

static void
handler(int sig)
{

	sh->signals[self]++;
}

static void
worker(void)
{
	sigset_t set, old;
	pid_t pid = getpid(), pgrp = getpgrp();

	(void)sigemptyset(&set);
	(void)sigaddset(&set, SIGUSR2);
	while (!sh->stop) {
		if (getpgid(0) != pgrp || getpgid(pid) != pgrp ||
		    sigprocmask(SIG_BLOCK, &set, &old) != 0 ||
		    sigismember(&old, SIGUSR2) ||
		    sigprocmask(SIG_SETMASK, &old, &set) != 0 ||
		    !sigismember(&set, SIGUSR2)) {
			sh->errors[self]++;
			(void)sigemptyset(&set);
			(void)sigaddset(&set, SIGUSR2);
		}
		sh->calls[self]++;
	}
}

/* Each sender sends to all workers; 'sent' is the call count of each worker at
 * the last signal of this sender.
 */
static void
sender(void)
{
	long sent[NWORKERS];
	int i;

	for (i = 0; i < NWORKERS; i++)
		sent[i] = -1;
	while (!sh->stop)
		for (i = 0; i < NWORKERS; i++) {
			if (sh->calls[i] == sent[i])
				continue;
			sent[i] = sh->calls[i];
			if (kill(sh->pids[i], SIGUSR1) != 0)
				sh->errors[self]++;
			sh->calls[self]++;
		}
}

/* SIGUSR2 is blocked, except in sigsuspend(2). */
static void
ping_pong(int peer, int first)
{
	sigset_t empty;
	long n;

	(void)sigemptyset(&empty);
	if (first)
		(void)kill(sh->pids[peer], SIGUSR2);
	while (!sh->stop) {
		n = sh->signals[self];
		(void)sigsuspend(&empty);
		if (sh->signals[self] != n + 1)
			sh->errors[self]++;
		sh->calls[self]++;
		(void)kill(sh->pids[peer], SIGUSR2);
	}
}

int
main(void)
{
	struct sigaction sa;
	sigset_t set;
	pid_t pid;
	int i, status, bad = 0;

	sh = mmap(NULL, sizeof(*sh), PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_SHARED, -1, 0);
	if (sh == MAP_FAILED)
		err(1, "mmap");
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handler;
	(void)sigaction(SIGUSR1, &sa, NULL);
	(void)sigaction(SIGUSR2, &sa, NULL);
	(void)sigemptyset(&set);
	(void)sigaddset(&set, SIGUSR2);

	for (i = 0; i < NPROCS; i++) {
		if ((pid = fork()) == -1)
			err(1, "fork");
		if (pid != 0) {
			sh->pids[i] = pid;
			continue;
		}
		self = i;
		alarm(LIMIT_S);
		if (i >= NWORKERS + NSENDERS)
			(void)sigprocmask(SIG_BLOCK, &set, NULL);
		sleep(1);		/* until all processes are there */
		if (i < NWORKERS)
			worker();
		else if (i < NWORKERS + NSENDERS)
			sender();
		else
			ping_pong(i == NPROCS - 1 ? i - 1 : i + 1,
			    i == NPROCS - 1);
		_exit(0);
	}
	sleep(RUN_S + 1);
	sh->stop = 1;
	sleep(1);
	for (i = 0; i < NPROCS; i++) {
		/* One of the two waits for a signal that does not come. */
		if (i >= NWORKERS + NSENDERS)
			(void)kill(sh->pids[i], SIGKILL);
		if (waitpid(sh->pids[i], &status, 0) != sh->pids[i])
			err(1, "waitpid");
		if (i < NWORKERS + NSENDERS && status != 0) {
			printf("FAIL: process %d ended with status 0x%x\n", i,
			    status);
			bad = 1;
		}
		if (sh->errors[i] != 0 || sh->calls[i] < 100 ||
		    (i < NWORKERS && sh->signals[i] < 100)) {
			printf("FAIL: process %d: %ld errors, %ld calls, %ld "
			    "signals\n", i, sh->errors[i], sh->calls[i],
			    sh->signals[i]);
			bad = 1;
		}
	}
	if (!bad)
		printf("ok: %ld calls and %ld signals in worker 0, %ld waits in "
		    "sigsuspend\n", sh->calls[0], sh->signals[0],
		    sh->calls[NPROCS - 1]);
	return bad;
}
