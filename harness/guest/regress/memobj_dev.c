/*
 * Check mmap(2) of a character device (CDEV_MMAP). memobj_drv.c gives a
 * memory object of two pages; the process and the driver must see the
 * same pages.
 */
#include <sys/mman.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define DEV	"/dev/mobjtest"

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	if (!ok)
		failures++;
}

int main(void)
{
	char buf[16];
	char *p, *q;
	int fd, rfd;

	if ((fd = open(DEV, O_RDWR)) < 0) {
		check("open the test device", 0);
		return 1;
	}

	p = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	check("mmap of a character device", p != MAP_FAILED);
	if (p == MAP_FAILED)
		return 1;
	check("the mapping has the pages of the driver",
	    !strcmp(p, "device page 0") && !strcmp(p + 4096, "device page 1"));

	strcpy(p + 100, "client");
	check("the driver sees a store to the mapping",
	    pread(fd, buf, 7, 100) == 7 && !strcmp(buf, "client"));

	q = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 4096);
	check("mmap of a character device at an offset",
	    q != MAP_FAILED && !strcmp(q, "device page 1"));

	errno = 0;
	check("the driver refuses a range after the end of the object",
	    mmap(NULL, 3 * 4096, PROT_READ, MAP_SHARED, fd, 0) == MAP_FAILED &&
	    errno == EINVAL);

	if ((rfd = open(DEV, O_RDONLY)) >= 0) {
		errno = 0;
		check("a writable shared mapping needs a writable descriptor",
		    mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, rfd,
		    0) == MAP_FAILED && errno == EACCES);
		close(rfd);
	}

	if ((rfd = open("/dev/null", O_RDWR)) >= 0) {
		errno = 0;
		check("mmap of a device without mmap fails with ENODEV",
		    mmap(NULL, 4096, PROT_READ, MAP_SHARED, rfd, 0) ==
		    MAP_FAILED && errno == ENODEV);
		close(rfd);
	}

	munmap(p, 8192);
	close(fd);
	return failures ? 1 : 0;
}
