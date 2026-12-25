/*
 * dev_blksize: the files of devfs and procfs have a usable st_blksize.
 *
 * stdio takes the size of its buffer from st_blksize, and a large fwrite(3)
 * goes to write(2) in parts of that size. libvtreefs (devfs, procfs) did not
 * set st_blksize, so it was 0, and stdio then used BUFSIZ (1024 bytes).
 * Thus "curl -o /dev/null" wrote each 16 KB block of a download with 16
 * write(2) calls, and was limited by the system calls.
 *
 * The check reads st_blksize of some devfs and procfs files, and counts
 * the write(2) calls of one 64 KB fwrite(3) to /dev/null: the stream
 * writes through a function that counts the calls (funopen(3)), with the
 * buffer size that stdio takes from st_blksize.
 */
#include <sys/stat.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MIN_BLKSIZE	4096

static int failures;
static int writes;

static void
check_blksize(const char *path)
{
	struct stat st;

	if (stat(path, &st) != 0) {
		printf("FAIL: stat %s\n", path);
		failures++;
		return;
	}
	if (st.st_blksize < MIN_BLKSIZE) {
		printf("FAIL: %s: st_blksize %d, expected at least %d\n", path,
		    (int)st.st_blksize, MIN_BLKSIZE);
		failures++;
	} else
		printf("%s: st_blksize %d\n", path, (int)st.st_blksize);
}

static int
count_write(void *cookie, const char *buf, int len)
{
	writes++;
	return write(*(int *)cookie, buf, len);
}

int
main(void)
{
	static char data[65536];
	struct stat st;
	FILE *fp;
	int fd;

	check_blksize("/dev/null");
	check_blksize("/dev/zero");
	check_blksize("/proc/meminfo");

	/*
	 * The write calls of one large fwrite(3) to /dev/null, with the buffer
	 * size that stdio takes from st_blksize.
	 */
	if ((fd = open("/dev/null", O_WRONLY)) < 0) {
		printf("FAIL: open /dev/null\n");
		return 1;
	}
	if ((fp = funopen(&fd, NULL, count_write, NULL, NULL)) == NULL) {
		printf("FAIL: funopen\n");
		return 1;
	}
	if (fstat(fd, &st) != 0 || setvbuf(fp, NULL, _IOFBF,
	    st.st_blksize > 0 ? (size_t)st.st_blksize : BUFSIZ) != 0) {
		printf("FAIL: setvbuf\n");
		return 1;
	}
	fwrite(data, 1, sizeof(data), fp);
	fflush(fp);
	fclose(fp);
	printf("one 64 KB fwrite to /dev/null: %d write calls\n", writes);
	if (writes > (int)sizeof(data) / MIN_BLKSIZE) {
		printf("FAIL: %d write calls, expected at most %d\n", writes,
		    (int)sizeof(data) / MIN_BLKSIZE);
		failures++;
	}
	close(fd);

	return failures != 0;
}
