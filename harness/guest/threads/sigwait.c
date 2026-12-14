/*
 * Check sigwait(3) and sigtimedwait(2): PM gives a blocked signal to a
 * thread that waits for it, also a signal for the process while the main
 * thread waits in another call. pthread_cancel(3) interrupts the wait.
 */
#include <sys/wait.h>

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static sigset_t usr1, usr2;
static volatile int got;

static void *sigwait_thread(void *arg)
{
	int sig = 0;

	got = sigwait(arg, &sig) == 0 ? sig : -1;
	return NULL;
}

static void pending_signal(void)
{
	int sig = 0;

	kill(getpid(), SIGUSR1);
	check("sigwait accepts a pending signal",
	    sigwait(&usr1, &sig) == 0 && sig == SIGUSR1);
}

static void timeout(void)
{
	struct timespec ts = { 0, 300000000 }, zero = { 0, 0 };
	siginfo_t info;
	double start = now(), t;
	int r;

	r = sigtimedwait(&usr1, &info, &ts);
	t = now() - start;
	check("sigtimedwait times out with EAGAIN",
	    r == -1 && errno == EAGAIN && t >= 0.25 && t < 2);
	r = sigtimedwait(&usr1, &info, &zero);
	check("sigtimedwait with a zero time-out polls",
	    r == -1 && errno == EAGAIN);
	kill(getpid(), SIGUSR1);
	r = sigtimedwait(&usr1, &info, &zero);
	check("sigtimedwait fills siginfo",
	    r == SIGUSR1 && info.si_signo == SIGUSR1);
}

/* The main thread waits in read(2) on a pipe. A signal for the process
 * from another process must go to the thread in sigwait, not stop the read.
 */
static void process_signal_to_thread(void)
{
	pthread_t t;
	int fds[2];
	pid_t pid;
	char c = 0;
	ssize_t n;

	got = 0;
	pipe(fds);
	pthread_create(&t, NULL, sigwait_thread, &usr1);
	if ((pid = fork()) == 0) {
		usleep(200000);
		kill(getppid(), SIGUSR1);
		usleep(300000);
		write(fds[1], "x", 1);
		_exit(0);
	}
	n = read(fds[0], &c, 1);
	pthread_join(t, NULL);
	waitpid(pid, NULL, 0);
	check("a signal for the process goes to the thread in sigwait",
	    got == SIGUSR1 && n == 1 && c == 'x');
	close(fds[0]);
	close(fds[1]);
}

static void thread_signal(void)
{
	pthread_t t;

	got = 0;
	pthread_create(&t, NULL, sigwait_thread, &usr2);
	usleep(100000);
	pthread_kill(t, SIGUSR2);
	pthread_join(t, NULL);
	check("pthread_kill wakes the thread in sigwait", got == SIGUSR2);
}

static void cancel(void)
{
	pthread_t t;
	void *result = NULL;

	got = 0;
	pthread_create(&t, NULL, sigwait_thread, &usr2);
	usleep(100000);
	pthread_cancel(t);
	pthread_join(t, &result);
	check("pthread_cancel ends a thread in sigwait",
	    result == PTHREAD_CANCELED && got == 0);
}

int
main(void)
{
	sigset_t both;

	sigemptyset(&usr1);
	sigaddset(&usr1, SIGUSR1);
	sigemptyset(&usr2);
	sigaddset(&usr2, SIGUSR2);
	both = usr1;
	sigaddset(&both, SIGUSR2);
	/* Threads get the mask of the main thread. */
	pthread_sigmask(SIG_BLOCK, &both, NULL);

	pending_signal();
	timeout();
	process_signal_to_thread();
	thread_signal();
	cancel();
	return failures != 0;
}
