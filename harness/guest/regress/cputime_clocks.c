/*
 * cputime_clocks: the CPU time clocks of POSIX: CLOCK_PROCESS_CPUTIME_ID,
 * CLOCK_THREAD_CPUTIME_ID, clock_getcpuclockid() and
 * pthread_getcpuclockid().
 *
 * Root cause: libc, libpthread and PM had no CPU time clocks, thus Mesa
 * (util/u_thread.c, pthread_getcpuclockid()) did not compile. The checks:
 * a thread that uses the CPU for some time has that time on its clock,
 * and a thread that sleeps does not; the process clock has the time of
 * all threads; the clocks of a different process and of a process that
 * does not exist.
 */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
static volatile int stop;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

static double
clock_s(clockid_t clk)
{
	struct timespec ts;

	if (clock_gettime(clk, &ts) != 0)
		return -1;
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/*
 * Use the CPU until the clock 'clk' has 'seconds' more, or until 20 s of
 * real time pass (a busy host can give the node less CPU time). Return the
 * real time that passed.
 */
static double
spin(clockid_t clk, double seconds)
{
	double start = clock_s(CLOCK_MONOTONIC), end = clock_s(clk) + seconds;

	while (clock_s(clk) < end && clock_s(CLOCK_MONOTONIC) < start + 20)
		;
	return clock_s(CLOCK_MONOTONIC) - start;
}

static void *
sleeper(void *arg)
{
	(void)arg;
	while (!stop)
		usleep(10000);
	return NULL;
}

int
main(void)
{
	clockid_t sclk, pclk;
	struct timespec res;
	pthread_t t;
	double self0, self1, sleep0, sleep1, proc0, proc1, real;
	pid_t child;

	alarm(90);
	check(clock_getres(CLOCK_THREAD_CPUTIME_ID, &res) == 0 &&
	    res.tv_sec == 0 && res.tv_nsec > 0, "clock_getres of the thread clock");

	pthread_create(&t, NULL, sleeper, NULL);
	check(pthread_getcpuclockid(t, &sclk) == 0, "pthread_getcpuclockid");
	check(clock_getcpuclockid(0, &pclk) == 0, "clock_getcpuclockid(0)");

	self0 = clock_s(CLOCK_THREAD_CPUTIME_ID);
	sleep0 = clock_s(sclk);
	proc0 = clock_s(pclk);
	real = spin(CLOCK_THREAD_CPUTIME_ID, 1.0);
	self1 = clock_s(CLOCK_THREAD_CPUTIME_ID);
	sleep1 = clock_s(sclk);
	proc1 = clock_s(CLOCK_PROCESS_CPUTIME_ID);
	stop = 1;
	pthread_join(t, NULL);

	/* The clocks move in ticks: a difference of exactly 1 s can be a little
	 * less than 1.0 as a double (1.001 - 0.001).
	 */
	check(self0 >= 0 && self1 - self0 >= 1.0 - 1e-6 && real < 20 &&
	    self1 - self0 <= real + 0.1,
	    "a thread that uses the CPU has that time on its clock, and not "
	    "more than the real time");
	check(sleep0 >= 0 && sleep1 - sleep0 < 0.1 * (self1 - self0) + 0.1,
	    "a thread that sleeps has little time on its clock");
	check(proc0 >= 0 && proc1 - proc0 >= self1 - self0 - 0.05 &&
	    proc1 >= self1,
	    "the process clock has the time of all threads");

	child = fork();
	if (child == 0) {
		spin(CLOCK_THREAD_CPUTIME_ID, 0.5);
		pause();
		_exit(0);
	}
	real = clock_s(CLOCK_MONOTONIC);
	while (clock_getcpuclockid(child, &pclk) == 0 && clock_s(pclk) < 0.5 &&
	    clock_s(CLOCK_MONOTONIC) < real + 30)
		usleep(100000);
	check(clock_getcpuclockid(child, &pclk) == 0 && clock_s(pclk) >= 0.5,
	    "the clock of a different process");
	kill(child, SIGKILL);
	waitpid(child, NULL, 0);
	check(clock_getcpuclockid(child, &pclk) == ESRCH,
	    "a process that does not exist gives ESRCH");
	check(clock_gettime(CLOCK_THREAD_CPUTIME_ID | 0x1234567, &res) == -1 &&
	    errno == EINVAL, "a thread clock of no thread gives EINVAL");

	if (failures == 0)
		printf("cputime_clocks: all checks pass\n");
	return failures != 0;
}
