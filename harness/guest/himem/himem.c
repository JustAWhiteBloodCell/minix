/*
 * Check that the system uses physical memory above 4 GB. Run it on a node
 * with more than 4 GB of memory (mxh up --memory 6144).
 *
 * The PC has device memory below 4 GB, so the RAM below 4 GB is less than
 * 4 GB. A process that has more than 4 GB of memory has pages above 4 GB.
 * The check fills each page with its own number and reads the numbers back:
 * through the page tables of the process, after a fork (copy-on-write: VM
 * copies the pages), and through a pipe (the kernel copies the data).
 */
#include <sys/mman.h>
#include <sys/wait.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHUNK		(64UL * 1024 * 1024)
#define TARGET		(4352UL * 1024 * 1024)	/* 4.25 GB */
#define NCHUNKS		(TARGET / CHUNK)
#define MARGIN		(64UL * 1024 * 1024)	/* memory for the others */

static int failures;
static char *chunk[NCHUNKS];
static size_t pagesize;

static void
check(const char *what, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

/* Read "pagesize total free ..." from /proc/meminfo. */
static int
meminfo(unsigned long *total, unsigned long *free)
{
	unsigned long size;
	FILE *fp;
	int n;

	if ((fp = fopen("/proc/meminfo", "r")) == NULL)
		return -1;
	n = fscanf(fp, "%lu %lu %lu", &size, total, free);
	fclose(fp);
	if (n != 3)
		return -1;
	*total *= size;
	*free *= size;
	return 0;
}

/* The value that a page has: its number, and a mark for each copy. */
static uint64_t
value(size_t c, size_t p, uint64_t mark)
{
	return ((uint64_t)c << 32 | p) ^ mark;
}

static void
fill(uint64_t mark, size_t step)
{
	size_t c, p;

	for (c = 0; c < NCHUNKS; c++)
		for (p = 0; p < CHUNK / pagesize; p += step)
			*(uint64_t *)(chunk[c] + p * pagesize) = value(c, p, mark);
}

/* Return the number of pages that do not have the value of 'mark'. */
static size_t
verify(uint64_t mark, size_t step)
{
	size_t c, p, bad = 0;

	for (c = 0; c < NCHUNKS; c++)
		for (p = 0; p < CHUNK / pagesize; p += step)
			if (*(uint64_t *)(chunk[c] + p * pagesize) !=
			    value(c, p, mark))
				bad++;
	return bad;
}

int
main(void)
{
	unsigned long total, free;
	size_t c, bad;
	int fds[2], status;
	pid_t pid;
	char *copy;

	pagesize = (size_t)sysconf(_SC_PAGESIZE);

	if (meminfo(&total, &free) != 0) {
		check("/proc/meminfo can be read", 0);
		return 1;
	}
	printf("memory: total %lu MB, free %lu MB\n", total >> 20, free >> 20);
	check("the system uses memory above 4 GB (total more than 4.5 GB)",
	    total > 4608UL * 1024 * 1024);
	if (free < TARGET + MARGIN) {
		check("there is enough free memory for the check", 0);
		return 1;
	}

	for (c = 0; c < NCHUNKS; c++) {
		chunk[c] = mmap(NULL, CHUNK, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE | MAP_PREALLOC, -1, 0);
		if (chunk[c] == MAP_FAILED)
			break;
	}
	check("a process gets 4.25 GB of memory", c == NCHUNKS);
	if (c != NCHUNKS)
		return 1;

	fill(0, 1);
	bad = verify(0, 1);
	printf("pages with a bad value: %zu\n", bad);
	check("each page keeps its own value", bad == 0);

	/*
	 * After a fork, the child changes each 64th page. VM copies these
	 * pages (copy-on-write). The parent must not see the changes.
	 */
	if ((pid = fork()) == 0) {
		fill(0xC0FFEE, 64);
		_exit(verify(0xC0FFEE, 64) == 0 ? 0 : 1);
	}
	check("fork", pid > 0);
	if (pid > 0) {
		waitpid(pid, &status, 0);
		check("the child sees its copies of the pages",
		    WIFEXITED(status) && WEXITSTATUS(status) == 0);
		check("the parent keeps its pages after the child writes",
		    verify(0, 1) == 0);
	}

	/* The kernel copies data from and to each chunk through a pipe. */
	if (pipe(fds) != 0 || (copy = malloc(pagesize)) == NULL) {
		check("pipe and buffer", 0);
		return 1;
	}
	bad = 0;
	for (c = 0; c < NCHUNKS; c++) {
		char *last = chunk[c] + CHUNK - pagesize;
		if (write(fds[1], last, pagesize) != (ssize_t)pagesize ||
		    read(fds[0], copy, pagesize) != (ssize_t)pagesize ||
		    memcmp(copy, last, pagesize) != 0)
			bad++;
		memset(copy, 0x5A, pagesize);
		if (write(fds[1], copy, pagesize) != (ssize_t)pagesize ||
		    read(fds[0], chunk[c], pagesize) != (ssize_t)pagesize ||
		    memcmp(copy, chunk[c], pagesize) != 0)
			bad++;
	}
	check("the kernel copies data from and to each chunk (pipe)", bad == 0);

	printf("%d failures\n", failures);
	return failures != 0;
}
