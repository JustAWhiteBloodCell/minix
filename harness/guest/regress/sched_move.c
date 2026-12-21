/*
 * Check that the scheduler can move busy processes between CPUs while other
 * processes preempt them and call servers.
 *
 * Root cause of the issue: sched_proc() of the kernel decided whether the
 * process was runnable, then moved its FPU context away from the old CPU
 * (leave_cpu_fpu()). On another CPU, that releases the big kernel lock
 * while the other CPU does the request. In that time, the old CPU could make
 * the process runnable again and put it on its own run queue (for example,
 * with the reply of a server). sched_proc() then changed p_cpu
 * with no dequeue: the process stayed on the run queue of a CPU that was
 * not its CPU. When it blocked, dequeue() searched the wrong run queue, and
 * the old CPU later found a process that was not runnable on its run queue
 * (panic "proc_is_runnable(rp)" in pick_proc()).
 *
 * In the kernel trace of the issue, the process waited for a reply of VFS
 * when SCHED moved it, and VFS replied on the old CPU while the lock was
 * free.
 *
 * The kernel asserts in pick_proc() that a process on the run queue of a
 * CPU has that CPU (p_cpu): this shows the incorrect state at once. This
 * program makes the load that moves such processes: busy processes that
 * use the FPU and call VFS all the time, and that start and stop, so that
 * the balance of the scheduler moves them each second; pairs of processes
 * that send messages through pipes, and pairs that send signals, so that
 * the CPUs change between processes often.
 */
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DURATION	12	/* seconds of load; the regress check has 20 s */
#define NSPIN		6	/* busy processes */
#define NPAIR		3	/* pairs of processes that use pipes */
#define NSIG_PAIR	3	/* pairs of processes that send signals */

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	if (!ok)
		failures++;
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void spin(double seconds)
{
	double end = now() + seconds;
	volatile unsigned long n = 0;

	while (now() < end)
		n++;
}

/*
 * Work for 'seconds' with calls to VFS in between: the process uses the
 * FPU, uses full quanta, and at most times waits for a reply of VFS. This
 * is the state that sched_proc() handled wrongly.
 */
static void work_and_call(int fd, double seconds)
{
	double end = now() + seconds, x = 1.0;

	while (now() < end) {
		x = x * 1.0000001 + 0.5;
		(void) lseek(fd, 0, SEEK_CUR);
	}
	if (x < 0)
		printf("%f\n", x);
}

/* Work for 300 ms, then sleep for 200 ms: the load of each CPU changes. */
static void spinner(int i)
{
	int fd = open("/dev/null", O_RDONLY);

	for (;;) {
		work_and_call(fd, 0.3);
		usleep(200000 + 10000 * i);
	}
}

/* Send a byte to the other process, wait for its byte, and work a little. */
static void pinger(int in, int out)
{
	char c = 'x';

	for (;;) {
		if (write(out, &c, 1) != 1 || read(in, &c, 1) != 1)
			_exit(2);
		spin(0.00005);
	}
}

static volatile sig_atomic_t got_signal;

static void on_signal(int sig)
{
	(void) sig;
	got_signal = 1;
}

/*
 * Send SIGUSR1 to the other process and wait for its signal, with a little
 * work in between. PM stops and resumes the process for each signal
 * (sys_runctl()), on the CPU of the process.
 */
static void signaler(pid_t other, int first)
{
	sigset_t block, wait;

	sigemptyset(&block);
	sigaddset(&block, SIGUSR1);
	sigprocmask(SIG_BLOCK, &block, &wait);
	sigdelset(&wait, SIGUSR1);
	for (;;) {
		if (first || got_signal) {
			got_signal = 0;
			spin(0.0002);
			if (kill(other, SIGUSR1) != 0)
				_exit(2);
		}
		first = 0;
		sigsuspend(&wait);
	}
}

int main(int argc, char **argv)
{
	pid_t pids[NSPIN + 2 * NPAIR + 2 * NSIG_PAIR];
	int n = 0, i, status, killed = 0, duration;
	double start;

	/* The seconds of load: the argument, else DURATION. */
	duration = argc > 1 ? atoi(argv[1]) : DURATION;
	if (duration <= 0)
		duration = DURATION;
	alarm(duration + 60);

	for (i = 0; i < NSPIN; i++) {
		if ((pids[n] = fork()) == 0) {
			spinner(i);
			_exit(0);
		}
		n++;
	}
	for (i = 0; i < NPAIR; i++) {
		int a[2], b[2];

		if (pipe(a) != 0 || pipe(b) != 0) {
			perror("pipe");
			return 1;
		}
		if ((pids[n++] = fork()) == 0) {
			pinger(a[0], b[1]);
			_exit(0);
		}
		if ((pids[n++] = fork()) == 0) {
			pinger(b[0], a[1]);
			_exit(0);
		}
		close(a[0]);
		close(a[1]);
		close(b[0]);
		close(b[1]);
	}

	signal(SIGUSR1, on_signal);
	for (i = 0; i < NSIG_PAIR; i++) {
		int p[2];
		pid_t a, b;

		/* The second process gives its process ID to the first one. */
		if (pipe(p) != 0) {
			perror("pipe");
			return 1;
		}
		if ((a = pids[n++] = fork()) == 0) {
			close(p[1]);
			if (read(p[0], &b, sizeof(b)) != sizeof(b))
				_exit(2);
			signaler(b, 0);
		}
		if ((pids[n++] = fork()) == 0) {
			close(p[0]);
			b = getpid();
			if (write(p[1], &b, sizeof(b)) != sizeof(b))
				_exit(2);
			signaler(a, 1);
		}
		close(p[0]);
		close(p[1]);
	}

	start = now();
	while (now() - start < duration)
		sleep(1);

	for (i = 0; i < n; i++)
		kill(pids[i], SIGKILL);
	for (i = 0; i < n; i++) {
		if (waitpid(pids[i], &status, 0) == pids[i] &&
		    WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL)
			killed++;
	}
	check("all processes ran until the end of the load", killed == n);
	check("the system runs after the load", now() - start >= duration);
	return failures ? 1 : 0;
}
