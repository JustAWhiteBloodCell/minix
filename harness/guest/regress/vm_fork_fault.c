/*
 * fork(2) while a second thread writes: 'vm_fork_fault SECONDS'.
 *
 * In each of 4 processes, a thread writes a number that grows to its pages, in
 * order, again and again, and the main thread forks all the time. VM handles the
 * page faults of the writer and the fork on different CPUs. The child has the
 * pages at one time: an earlier page has the same number as a later page, or the
 * next one, and the pages of the child do not change. If the fork has no lock for
 * the space, the child and the parent use one page together, or VM uses a region
 * that changes.
 *
 * The program also compares the free memory before and after.
 */
#include <sys/mman.h>
#include <sys/wait.h>

#include <err.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#ifndef PROCS
#define PROCS		4
#endif
#define PAGE		4096
#ifndef PAGES
#define PAGES		1024
#endif
#define MAX_LOST	2048	/* pages that other processes can use */

static volatile unsigned *mem;
static volatile int stop;

#define WORD(i)		mem[(i) * (PAGE / sizeof(unsigned))]

static long
avail_pages(void)
{
	unsigned long pagesize, total, free, largest, cached;
	FILE *fp;
	int n;

	if ((fp = fopen("/proc/meminfo", "r")) == NULL)
		return -1;
	n = fscanf(fp, "%lu %lu %lu %lu %lu", &pagesize, &total, &free,
	    &largest, &cached);
	fclose(fp);
	return n == 5 ? (long)(free + cached) : -1;
}

static void *
writer(void *arg)
{
	unsigned n;
	int i;

	for (n = 1; !stop; n++)
		for (i = 0; i < PAGES; i++)
			WORD(i) = n;
	return NULL;
}

/* The checks of the child. It calls no function that can need a lock. */
static int
child(void)
{
	static unsigned copy[PAGES];
	int i, k;

	for (i = 0; i < PAGES; i++) {
		copy[i] = WORD(i);
		if (i > 0 && copy[i] != copy[i - 1] && copy[i] != copy[0] &&
		    copy[i] + 1 != copy[0])
			return 1;	/* a page of a different time */
		if (i > 0 && copy[i] > copy[i - 1])
			return 1;
	}
	for (i = 0; i < PAGES; i += 2)
		WORD(i) = ~0U - i;
	for (k = 0; k < 3; k++)
		for (i = 0; i < PAGES; i++)
			if (WORD(i) != (i % 2 == 0 ? ~0U - i : copy[i]))
				return 2;	/* a page of the parent */
	return 0;
}

static int
process(int seconds)
{
	time_t end = time(NULL) + seconds;
	pthread_t thread;
	unsigned long forks = 0;
	int status, failures = 0;
	pid_t pid;

	mem = mmap(NULL, PAGES * PAGE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	if (mem == MAP_FAILED)
		err(1, "mmap");
	if (pthread_create(&thread, NULL, writer, NULL) != 0)
		errx(1, "pthread_create");
	while (time(NULL) < end && failures == 0) {
		if ((pid = fork()) == -1)
			err(1, "fork");
		if (pid == 0)
			_exit(child());
		if (waitpid(pid, &status, 0) != pid)
			err(1, "waitpid");
		if (status != 0) {
			printf("FAIL: fork %lu: status 0x%x of the child (1: "
			    "pages of different times, 2: a page that the "
			    "parent changes)\n", forks, status);
			failures++;
		}
		forks++;
	}
	stop = 1;
	pthread_join(thread, NULL);
	printf("%lu forks\n", forks);
	return failures != 0;
}

int
main(int argc, char **argv)
{
	int i, status, failures = 0, seconds = argc > 1 ? atoi(argv[1]) : 5;
	long before, after;

	alarm(seconds + 60);
	setvbuf(stdout, NULL, _IONBF, 0);
	before = avail_pages();
	for (i = 0; i < PROCS; i++)
		switch (fork()) {
		case -1:
			err(1, "fork");
		case 0:
			alarm(seconds + 60);
			_exit(process(seconds));
		}
	while (wait(&status) > 0)
		if (status != 0) {
			printf("FAIL: a process has status 0x%x\n", status);
			failures++;
		}
	sleep(1);
	after = avail_pages();
	printf("free pages: %ld before, %ld after\n", before, after);
	if (before - after > MAX_LOST) {
		printf("FAIL: %ld pages did not come back\n", before - after);
		failures++;
	}
	return failures != 0;
}
