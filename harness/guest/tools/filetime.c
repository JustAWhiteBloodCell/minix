/*
 * Check that a file system gives a file the time that the processes see.
 *
 * Usage: filetime FILE REPEATS
 *
 * A process reads the real time with clock_gettime(2), and a file system
 * server gets the time with clock_time() of libsys. The two must agree: a
 * change to a file must not get a time before the time that the process
 * read before the change. The tool waits until the real time goes to a new
 * second, writes FILE at once, and compares the modification time of FILE
 * with that second. The kernel counts its clock ticks some time after the
 * TSC passes them, so a clock from the ticks is behind just after the
 * second changes.
 *
 * Output: "filetime EARLY": the writes that got a time before the second.
 * Exit status 1 if a write got an early time.
 */
#include <sys/stat.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	struct timespec ts;
	struct stat st;
	time_t second;
	long repeats, i, early = 0;
	int fd;

	if (argc != 3) {
		fprintf(stderr, "usage: filetime FILE REPEATS\n");
		return 2;
	}
	repeats = atol(argv[2]);

	for (i = 0; i < repeats; i++) {
		clock_gettime(CLOCK_REALTIME, &ts);
		second = ts.tv_sec;
		while (ts.tv_sec == second)
			clock_gettime(CLOCK_REALTIME, &ts);

		if ((fd = open(argv[1], O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0 ||
		    write(fd, "x", 1) != 1 || close(fd) != 0 ||
		    stat(argv[1], &st) != 0) {
			perror(argv[1]);
			return 2;
		}
		if (st.st_mtime < ts.tv_sec) {
			if (early++ < 5)
				printf("time %lld, file %lld\n",
				    (long long) ts.tv_sec,
				    (long long) st.st_mtime);
		}
	}
	unlink(argv[1]);

	printf("filetime %ld\n", early);
	return early != 0;
}
