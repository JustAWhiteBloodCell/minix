/*
 * The process lists of MIB give one entry for a process with threads, and
 * procfs lists such a process.
 *
 * Root cause: a thread is a PM slot with the THREAD flag and the PID of its
 * process. The MIB lists (minix.proc.list and kern.proc2) took each slot in
 * use as a process. Thus a process with threads had one entry for each
 * thread, all with the same PID. procfs makes one /proc/PID directory for
 * each entry of minix.proc.list: the second directory with the same name
 * failed an assert in libvtreefs, and procfs stopped. On a computer with an
 * Intel GPU, the threads of the i915 service caused this at boot time.
 *
 * The program makes threads that wait, then examines the two lists and
 * reads /proc two times.
 */
#include <sys/types.h>
#include <sys/sysctl.h>
#include <minix/sysctl.h>

#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NTHREADS	4

static int failures;
static int fds[2];

static void
check(int ok, const char *title)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static void *
waiter(void *arg)
{
	char c;

	(void)arg;
	(void)read(fds[0], &c, 1);
	return NULL;
}

/* The number of entries of minix.proc.list with the PID, or -1. */
static int
proc_list_count(pid_t pid)
{
	int mib[] = { CTL_MINIX, MINIX_PROC, PROC_LIST };
	struct minix_proc_list *list;
	size_t size = 0;
	int i, n, count = 0;

	if (sysctl(mib, 3, NULL, &size, NULL, 0) != 0 ||
	    (list = malloc(size)) == NULL)
		return -1;
	if (sysctl(mib, 3, list, &size, NULL, 0) != 0) {
		free(list);
		return -1;
	}
	n = size / sizeof(*list);
	for (i = 0; i < n; i++)
		if ((list[i].mpl_flags & MPLF_IN_USE) &&
		    list[i].mpl_pid == pid)
			count++;
	free(list);
	return count;
}

/* The number of entries that kern.proc2 gives for KERN_PROC_PID, or -1. */
static int
proc2_count(pid_t pid)
{
	int mib[] = { CTL_KERN, KERN_PROC2, KERN_PROC_PID, 0,
	    sizeof(struct kinfo_proc2), 0 };
	size_t size = 0;

	mib[3] = pid;
	if (sysctl(mib, 6, NULL, &size, NULL, 0) != 0)
		return -1;
	return size / sizeof(struct kinfo_proc2);
}

/* Read /proc: 1 if it has the directory of the PID, 0 if not, -1 on error. */
static int
proc_has(pid_t pid)
{
	struct dirent *d;
	char name[16];
	DIR *dir;
	int found = 0;

	snprintf(name, sizeof(name), "%d", (int)pid);
	if ((dir = opendir("/proc")) == NULL)
		return -1;
	while ((d = readdir(dir)) != NULL)
		if (strcmp(d->d_name, name) == 0)
			found = 1;
	closedir(dir);
	return found;
}

int
main(void)
{
	pthread_t tid[NTHREADS];
	char buf[NTHREADS];
	pid_t pid = getpid();
	int i, n;

	alarm(60);
	if (pipe(fds) != 0) {
		perror("pipe");
		return 1;
	}
	for (i = 0; i < NTHREADS; i++)
		if (pthread_create(&tid[i], NULL, waiter, NULL) != 0) {
			printf("FAIL  pthread_create\n");
			return 1;
		}

	n = proc_list_count(pid);
	if (n != 1)
		printf("minix.proc.list: %d entries with PID %d\n", n, (int)pid);
	check(n == 1, "minix.proc.list has one entry for a process with "
	    "threads");

	n = proc2_count(pid);
	if (n != 1)
		printf("kern.proc2: %d entries with PID %d\n", n, (int)pid);
	check(n == 1, "kern.proc2 KERN_PROC_PID gives one entry for a process "
	    "with threads");

	check(proc_has(pid) == 1, "/proc has the directory of a process with "
	    "threads");
	check(proc_has(pid) == 1, "procfs answers a second read of /proc");

	memset(buf, 0, sizeof(buf));
	(void)write(fds[1], buf, sizeof(buf));
	for (i = 0; i < NTHREADS; i++)
		pthread_join(tid[i], NULL);

	return failures != 0;
}
