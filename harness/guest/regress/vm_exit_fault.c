/*
 * End processes at all points of their page faults: 'vm_exit_fault SECONDS'.
 *
 * Some parents make children that map memory, write to each page and unmap it,
 * without an end. Half of the children do this in two processes that share the
 * pages after a fork, thus the faults also copy pages. The parent kills each
 * child after a short time that changes.
 *
 * With threads (boot option vm_threads), a thread of VM can receive the page fault
 * of a process and then wait for the VM lock, while a different thread handles the
 * end of that process. The first thread must then drop the page fault: the process
 * is not there, and VM stopped with "invalid caller" or "sys_vmctl failed". The
 * program also compares the free memory before and after: VM must free the pages of
 * each process.
 */
#include <sys/mman.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define PARENTS		8
#define PAGE		4096
#define PAGES		16
#define MAX_LOST	2048	/* pages that other processes can use */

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

static char *
fill(void)
{
	char *p;
	int i;

	p = mmap(NULL, PAGES * PAGE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	if (p == MAP_FAILED)
		_exit(1);
	for (i = 0; i < PAGES; i++)
		p[i * PAGE] = i + 1;
	return p;
}

static void
faults(int do_fork)
{
	char *p;
	int i, status;

	for (;;) {
		p = fill();
		if (do_fork) {
			switch (fork()) {
			case -1:
				break;	/* too many processes: see parent() */
			case 0:
				for (i = 0; i < PAGES; i++)
					p[i * PAGE]++;
				_exit(0);
			}
		}
		for (i = 0; i < PAGES; i++) {
			if (p[i * PAGE] != i + 1)
				_exit(3);
			p[i * PAGE] = i + 1;
		}
		if (do_fork)
			(void)wait(&status);
		munmap(p, PAGES * PAGE);
	}
}

static int
parent(int seed, time_t end)
{
	volatile int spin;
	pid_t pid;
	int n, status;

	srandom(seed);
	for (n = 0; time(NULL) < end; n++) {
		/* init waits for the children of the killed processes: they
		 * can use all processes for a short time.
		 */
		while ((pid = fork()) == -1)
			usleep(10000);
		if (pid == 0)
			faults(n & 1);
		for (spin = random() % 200000; spin > 0; spin--)
			;
		kill(pid, SIGKILL);
		if (waitpid(pid, &status, 0) != pid || !WIFSIGNALED(status) ||
		    WTERMSIG(status) != SIGKILL) {
			printf("FAIL: status 0x%x of a killed child\n", status);
			return 1;
		}
	}
	return n > 0 ? 0 : 1;
}

int
main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 10;
	time_t end = time(NULL) + seconds;
	long before, after;
	int i, status, r = 0;

	alarm(seconds + 30);
	before = avail_pages();
	for (i = 0; i < PARENTS; i++)
		if (fork() == 0)
			_exit(parent(i + 1, end));
	while (wait(&status) > 0)
		if (status != 0)
			r = 1;
	sleep(1);		/* init waits for the last grandchildren */
	after = avail_pages();
	if (before < 0 || after < 0 || before - after > MAX_LOST) {
		printf("FAIL: %ld free pages before, %ld after\n", before, after);
		r = 1;
	}
	printf("%s: ends of processes in page faults\n", r ? "FAIL" : "ok");
	return r;
}
