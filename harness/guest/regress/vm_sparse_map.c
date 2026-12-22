/*
 * A large mapping costs memory only for the pages that the process uses.
 *
 * VM kept one pointer for each page of a region in one array. A mapping of 256 GB
 * thus needed 512 MB of the heap of VM before the process used a page, and an
 * munmap(2) of it made a page table for each 2 MB of the range. The pages of a
 * region are in a tree that has only the nodes in use, and a clear of a range
 * skips the page tables that do not exist.
 *
 * The program maps such a region, writes pages that are far apart, makes holes at
 * the start, in the middle and at the end, forks, and compares all pages.
 */
#include <sys/mman.h>
#include <sys/wait.h>

#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define GB	(1UL << 30)
#define SIZE	(256 * GB)
#define STEP	(GB + 5 * 4096)		/* a different slot in each node */
#define PAGES	(SIZE / STEP)

static int failures;
static char *base;

static int
gone(size_t off, size_t lo, size_t hi)
{
	return off < lo || off >= hi || (off >= SIZE / 2 && off < SIZE / 2 + GB);
}

static void
check(const char *who, size_t lo, size_t hi)
{
	size_t i, bad = 0;

	for (i = 0; i < PAGES; i++)
		if (!gone(i * STEP, lo, hi) &&
		    *(size_t *)(base + i * STEP) != i + 1)
			bad++;
	/* A page that the process did not write reads as zero. */
	if (*(size_t *)(base + lo + GB / 2) != 0)
		bad++;
	if (bad != 0) {
		printf("FAIL: %s: %zu pages have a wrong value\n", who, bad);
		failures++;
	}
}

int
main(void)
{
	size_t i, lo = 3 * GB, hi = SIZE - 3 * GB;
	int round, status;
	pid_t pid;

	alarm(60);
	setvbuf(stdout, NULL, _IONBF, 0);

	for (round = 0; round < 20; round++) {
		base = mmap(NULL, SIZE, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE, -1, 0);
		if (base == MAP_FAILED) {
			printf("FAIL: round %d: a mapping of 256 GB fails\n",
			    round);
			return 1;
		}
		for (i = 0; i < PAGES; i++)
			*(size_t *)(base + i * STEP) = i + 1;
		if (munmap(base, lo) != 0 || munmap(base + hi, SIZE - hi) != 0 ||
		    munmap(base + SIZE / 2, GB) != 0)
			err(1, "munmap of a part");
		check("parent", lo, hi);

		if ((pid = fork()) == -1)
			err(1, "fork");
		if (pid == 0) {
			failures = 0;
			check("child", lo, hi);
			for (i = 0; i < PAGES; i++)
				if (!gone(i * STEP, lo, hi))
					*(size_t *)(base + i * STEP) = 0;
			_exit(failures != 0);
		}
		if (waitpid(pid, &status, 0) != pid || status != 0) {
			printf("FAIL: round %d: status 0x%x of the child\n",
			    round, status);
			failures++;
		}
		check("parent after the child", lo, hi);
		if (munmap(base, SIZE) != 0)
			err(1, "munmap");
		if (failures != 0)
			break;
	}
	return failures != 0;
}
