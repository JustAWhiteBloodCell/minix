/*
 * Check mmap(2) of a file on a file system without a backing device. For
 * such a file system, libfsdriver emulates the peek request of VM: it reads
 * the file into a local buffer (builtin_peek). The buffer is local (SELF),
 * so its address must go in the pointer of struct fsdriver_data. If the
 * address goes in the 32-bit grant field, an LP64 file system server
 * writes to a truncated address and gets SIGSEGV.
 */
#include <sys/mman.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define FILE_NAME "/proc/hz"	/* a file that does not change */

static int failures;

static void
check(const char *what, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		failures++;
}

int
main(void)
{
	char buf[256];
	ssize_t len;
	char *map;
	int fd;

	if ((fd = open(FILE_NAME, O_RDONLY)) < 0) {
		check("open " FILE_NAME, 0);
		return 1;
	}
	len = read(fd, buf, sizeof(buf));
	check("read gives the contents of the file", len > 0);

	map = mmap(NULL, getpagesize(), PROT_READ, MAP_PRIVATE, fd, 0);
	check("mmap of a procfs file", map != MAP_FAILED);
	if (map != MAP_FAILED && len > 0)
		check("the mapping has the contents of the file",
		    memcmp(map, buf, len) == 0);
	close(fd);

	fd = open(FILE_NAME, O_RDONLY);
	check("procfs answers after the mmap", fd >= 0 &&
	    read(fd, buf, sizeof(buf)) == len);
	return failures ? 1 : 0;
}
