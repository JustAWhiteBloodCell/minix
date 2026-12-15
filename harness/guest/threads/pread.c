/*
 * Check that pread(2) and pwrite(2) do not use or change the file offset,
 * also when other threads use the descriptor at the same time. One thread
 * reads byte 0 with pread; the other thread seeks to byte 1 and reads.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SECONDS	2

static int fd;
static volatile int stop, pread_errors;

static void *preader(void *arg)
{
	char c;

	(void)arg;
	while (!stop) {
		if (pread(fd, &c, 1, 0) != 1 || c != 'A')
			pread_errors++;
	}
	return NULL;
}

static int check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	return ok;
}

int main(void)
{
	char path[] = "/tmp/pread.XXXXXX", c;
	int ok, read_errors, fds[2];
	pthread_t t;
	time_t end;
	long n;

	if ((fd = mkstemp(path)) < 0 || write(fd, "AB", 2) != 2) {
		printf("FAIL  mkstemp: %s\n", strerror(errno));
		return 1;
	}
	unlink(path);

	lseek(fd, 1, SEEK_SET);
	ok = check("pread does not change the file offset",
	    pread(fd, &c, 1, 0) == 1 && c == 'A' && read(fd, &c, 1) == 1 &&
	    c == 'B' && lseek(fd, 0, SEEK_CUR) == 2);
	ok &= check("pwrite does not change the file offset",
	    pwrite(fd, "a", 1, 0) == 1 && lseek(fd, 0, SEEK_CUR) == 2 &&
	    pread(fd, &c, 1, 0) == 1 && c == 'a' && pwrite(fd, "A", 1, 0) == 1);
	errno = 0;
	ok &= check("pread with a negative offset: EINVAL",
	    pread(fd, &c, 1, -1) < 0 && errno == EINVAL);
	pipe(fds);
	errno = 0;
	ok &= check("pread of a pipe: ESPIPE",
	    pread(fds[0], &c, 1, 0) < 0 && errno == ESPIPE);

	pthread_create(&t, NULL, preader, NULL);
	read_errors = 0;
	n = 0;
	end = time(NULL) + SECONDS;
	while (time(NULL) < end) {
		if (lseek(fd, 1, SEEK_SET) != 1 || read(fd, &c, 1) != 1 ||
		    c != 'B')
			read_errors++;
		n++;
	}
	stop = 1;
	pthread_join(t, NULL);
	printf("      %ld reads, %d bad reads, %d bad preads\n", n,
	    read_errors, pread_errors);
	ok &= check("pread in one thread and read in another do not mix",
	    read_errors == 0 && pread_errors == 0);
	return !ok;
}
