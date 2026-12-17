/*
 * Check that a process that the scheduler moved to a lower priority does
 * not wait long for the CPU.
 *
 * The scheduler (minix/servers/sched) lowers the priority of a process
 * each time that it uses a full quantum, and raises the priorities again
 * at a fixed period (balance_queues()). A process that makes many system
 * calls uses little of its own quantum: the servers do its work. Thus such
 * a process keeps its priority, and it is runnable nearly all the time.
 *
 * The program starts one such process ("caller") for each CPU: each opens
 * and closes a named pipe in a loop. The parent then uses the CPU in short
 * steps for SECONDS seconds, and measures the longest time between two
 * steps. The parent uses full quanta, so it goes below the callers, and
 * waits until the scheduler raises its priority again. That time must be
 * short: at most MAX_GAP seconds.
 *
 * At the end, the parent kills the callers one at a time and waits for each.
 * The parent has a low priority then, and its CPU can still have a caller,
 * while the CPU of a killed caller is free. The scheduler must move the
 * parent to a free CPU: the end must also take at most MAX_GAP seconds.
 *
 * Usage: sched_starve SECONDS
 */
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define FIFO_NAME	"/tmp/sched_starve.fifo"
#define MAX_GAP		2.0
#define STEP		0.001	/* seconds of CPU use in one step */

static double
now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* The priority of this process (field 7 of /proc/PID/psinfo). */
static int
priority(void)
{
	char path[64], buf[256], name[64], type, state;
	int fd, n, version, endpt, blocked, prio;

	snprintf(path, sizeof(path), "/proc/%d/psinfo", getpid());
	if ((fd = open(path, O_RDONLY)) < 0)
		return -1;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = '\0';
	if (sscanf(buf, "%d %c %d %63s %c %d %d", &version, &type, &endpt,
	    name, &state, &blocked, &prio) != 7)
		return -1;
	return prio;
}

int
main(int argc, char **argv)
{
	int mib[2] = { CTL_HW, HW_NCPU };
	int i, ncpu, fd, prio, lowest;
	size_t len = sizeof(ncpu);
	double seconds, start, end, last, t, gap = 0, stop;
	pid_t *pid;

	seconds = argc > 1 ? atof(argv[1]) : 12;
	if (sysctl(mib, 2, &ncpu, &len, NULL, 0) != 0 || ncpu < 1)
		ncpu = 1;
	if ((pid = calloc(ncpu, sizeof(*pid))) == NULL)
		return 2;

	unlink(FIFO_NAME);
	if (mkfifo(FIFO_NAME, 0666) != 0) {
		perror("mkfifo");
		return 2;
	}
	for (i = 0; i < ncpu; i++) {
		if ((pid[i] = fork()) == 0) {
			for (;;) {
				fd = open(FIFO_NAME, O_WRONLY | O_NONBLOCK);
				if (fd >= 0)
					close(fd);
			}
		}
	}

	lowest = prio = priority();
	start = last = now();
	end = start + seconds;
	while ((t = now()) < end) {
		if (t - last > gap)
			gap = t - last;
		last = t;
		while (now() - t < STEP)
			;
		if ((prio = priority()) > lowest)
			lowest = prio;
	}

	t = now();
	for (i = 0; i < ncpu; i++) {
		kill(pid[i], SIGKILL);
		waitpid(pid[i], NULL, 0);
	}
	stop = now() - t;
	unlink(FIFO_NAME);

	printf("%d callers; the longest wait for the CPU %.3f s, the end "
	    "%.3f s (each at most %.1f s); the lowest priority %d\n", ncpu,
	    gap, stop, MAX_GAP, lowest);
	return gap <= MAX_GAP && stop <= MAX_GAP ? 0 : 1;
}
