/*
 * mmap(2) of a file checks the access mode of the descriptor, and a fixed
 * address must be a multiple of the page size (POSIX).
 *
 * Root cause: VM refused only a shared writable mapping of a descriptor
 * that is not open for writing. A process could map a file that it had
 * opened only for writing, and read the file through the mapping. Also VM
 * accepted MAP_FIXED with an address that is not a multiple of the page
 * size.
 */
#include <sys/mman.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define PATH	"/tmp/mmap_access.dat"

static int failures;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s (errno %d)\n", what, errno);
		failures++;
	}
}

int
main(void)
{
	long page = sysconf(_SC_PAGESIZE);
	char *p;
	int fd;

	unlink(PATH);
	fd = open(PATH, O_WRONLY | O_CREAT, 0600);
	check(fd >= 0 && write(fd, "secret", 6) == 6, "the file");

	errno = 0;
	p = mmap(NULL, 6, PROT_READ, MAP_PRIVATE, fd, 0);
	check(p == MAP_FAILED && errno == EACCES,
	    "PROT_READ map of a write-only descriptor gives EACCES");
	if (p != MAP_FAILED)
		munmap(p, 6);
	errno = 0;
	p = mmap(NULL, 6, PROT_READ, MAP_SHARED, fd, 0);
	check(p == MAP_FAILED && errno == EACCES,
	    "shared map of a write-only descriptor gives EACCES");
	if (p != MAP_FAILED)
		munmap(p, 6);
	close(fd);

	fd = open(PATH, O_RDONLY);
	p = mmap(NULL, 6, PROT_READ, MAP_PRIVATE, fd, 0);
	check(p != MAP_FAILED && memcmp(p, "secret", 6) == 0,
	    "map of a read-only descriptor");
	if (p != MAP_FAILED)
		munmap(p, 6);
	close(fd);

	p = mmap(NULL, 2 * page, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
	check(p != MAP_FAILED, "an anonymous map");
	errno = 0;
	check(mmap(p + 1, page, PROT_READ, MAP_ANON | MAP_PRIVATE | MAP_FIXED,
	    -1, 0) == MAP_FAILED && errno == EINVAL,
	    "MAP_FIXED at an address that is not page-aligned gives EINVAL");
	check(mmap(p + page, page, PROT_READ,
	    MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0) == p + page,
	    "MAP_FIXED at a page-aligned address");
	munmap(p, 2 * page);

	unlink(PATH);
	if (failures == 0)
		printf("ok\n");
	return failures != 0;
}
