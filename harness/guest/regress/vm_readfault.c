/*
 * Check that VM uses no free page when it handles a read fault on a page
 * that is present. A kernel copy from a user buffer that has pages that are
 * not present makes VM handle the full range of the copy. VM then also
 * handles the pages that are present. For such a page VM must not allocate
 * a new page: it does not use the page, and the page stays allocated.
 *
 * The program writes a buffer to a file. Every second page of the buffer is
 * present, and each copy of the file system spans two pages. Then it
 * compares the free and cached pages of /proc/meminfo before and after.
 */
#include <sys/mman.h>

#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#define PAGES		512
#define ROUNDS		10
#define MAX_LOST	128	/* pages that other processes can use */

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

static int
one_round(int fd, size_t pg)
{
	char *buf;
	size_t i;
	int ok;

	buf = mmap(NULL, PAGES * pg, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	if (buf == MAP_FAILED)
		return 0;
	for (i = 0; i < PAGES; i += 2)
		buf[i * pg] = 1;
	ok = pwrite(fd, buf + pg / 2, (PAGES - 1) * pg, 0) ==
	    (ssize_t)((PAGES - 1) * pg);
	munmap(buf, PAGES * pg);
	return ok;
}

int
main(void)
{
	size_t pg = getpagesize();
	long before, after;
	int fd, i, ok = 1;

	if ((fd = open("vm_readfault.tmp", O_RDWR | O_CREAT | O_TRUNC,
	    0600)) == -1) {
		perror("open");
		return 1;
	}
	ok = one_round(fd, pg);	/* the file gets its blocks */
	before = avail_pages();
	for (i = 0; i < ROUNDS && ok; i++)
		ok = one_round(fd, pg);
	after = avail_pages();
	close(fd);
	unlink("vm_readfault.tmp");
	if (!ok || before < 0 || after < 0) {
		printf("FAIL  the check could not run\n");
		return 1;
	}
	printf("%s  a read fault on a present page uses no free page "
	    "(%ld pages lost)\n", before - after <= MAX_LOST ? "PASS" : "FAIL",
	    before - after);
	return before - after > MAX_LOST;
}
