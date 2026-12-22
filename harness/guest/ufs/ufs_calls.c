/*
 * Many short calls on one file from parallel processes: ufs_calls FILE PROCS
 * SECONDS.
 *
 * Each process calls lseek(2), which only VFS handles, and fstat(2) and
 * pread(2), for which VFS sends a request to the file server. Thus the threads
 * of VFS and of the file server start and stop to wait for requests all the
 * time, on all CPUs. The short sleeps change the CPUs that are idle.
 */
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define SIZE	64		/* bytes of the file */
#define CALLS	200		/* rounds between two looks at the clock */

static void
calls(const char *file, int seed, time_t end)
{
	char buf[SIZE] = "";
	struct stat sb;
	int fd, k;

	if ((fd = open(file, O_RDWR | O_CREAT, 0600)) == -1)
		err(1, "%s", file);
	if (pwrite(fd, buf, SIZE, 0) != SIZE)
		err(1, "pwrite");
	srandom(seed);
	while (time(NULL) < end)
		for (k = 0; k < CALLS; k++) {
			if (fstat(fd, &sb) == -1)
				err(1, "fstat");
			if (lseek(fd, 0, SEEK_SET) != 0)
				err(1, "lseek");
			if (pread(fd, buf, SIZE, 0) != SIZE)
				err(1, "pread");
			if (random() % 64 == 0)
				usleep(1);
		}
}

int
main(int argc, char **argv)
{
	int i, procs, status, failed = 0;
	time_t end;

	if (argc != 4)
		errx(1, "usage: ufs_calls FILE PROCS SECONDS");
	procs = atoi(argv[2]);
	end = time(NULL) + atoi(argv[3]);
	for (i = 0; i < procs; i++)
		switch (fork()) {
		case -1:
			err(1, "fork");
		case 0:
			calls(argv[1], i, end);
			_exit(0);
		}
	while (wait(&status) > 0)
		if (status != 0)
			failed++;
	if (failed != 0)
		printf("FAIL: %d processes failed\n", failed);
	return failed != 0;
}
