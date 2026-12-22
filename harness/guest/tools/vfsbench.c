/*
 * vfsbench OP NPROC CALLS: start NPROC processes. Each process makes CALLS
 * calls of OP. Then write the time of one call in microseconds (the wall
 * time divided by CALLS) and the wall time.
 *
 * OP is one of getpid (a call to PM), lseek, fstat, stat, dup, open and
 * read (calls to VFS; stat, open and read also go to the file system), or
 * readbig (64 KB of a file in the cache: the kernel copies them for the file
 * system), or miss (stat of a name that is not in the directory
 * /usr/tmp/vfsbench: the file system compares all names of the directory. Make
 * many files there first).
 * With more than one process, the time shows how well the calls of the
 * processes run in parallel. docs/ipc-without-bkl.md uses this program.
 */
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *ops[] = {
	"getpid", "lseek", "fstat", "stat", "dup", "open", "read",
	"readbig", "miss", NULL
};

static double
now(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec / 1e6;
}

static int
call(const char *op, int fd)
{
	struct stat st;
	static char big[65536];
	char buf[64];
	int d;

	if (strcmp(op, "getpid") == 0)
		return getpid() < 0 ? -1 : 0;
	if (strcmp(op, "lseek") == 0)
		return lseek(fd, 0, SEEK_SET) < 0 ? -1 : 0;
	if (strcmp(op, "fstat") == 0)
		return fstat(fd, &st);
	if (strcmp(op, "stat") == 0)
		return stat("/etc/passwd", &st);
	if (strcmp(op, "miss") == 0)
		return stat("/usr/tmp/vfsbench/none", &st) == 0 ? -1 : 0;
	if (strcmp(op, "dup") == 0) {
		if ((d = dup(fd)) < 0)
			return -1;
		return close(d);
	}
	if (strcmp(op, "open") == 0) {
		if ((d = open("/etc/passwd", O_RDONLY)) < 0)
			return -1;
		return close(d);
	}
	if (strcmp(op, "readbig") == 0)
		return pread(fd, big, sizeof(big), 0) == sizeof(big) ? 0 : -1;
	return pread(fd, buf, sizeof(buf), 0) < 0 ? -1 : 0;
}

int
main(int argc, char **argv)
{
	const char *op;
	int nproc, calls, i, j, fd, status, failed = 0;
	double t0, t;

	if (argc != 4) {
		fprintf(stderr, "usage: vfsbench OP NPROC CALLS\n");
		return 2;
	}
	op = argv[1];
	nproc = atoi(argv[2]);
	calls = atoi(argv[3]);
	for (i = 0; ops[i] != NULL && strcmp(ops[i], op) != 0; i++)
		;
	if (ops[i] == NULL || nproc < 1 || calls < 1) {
		fprintf(stderr, "vfsbench: bad operation or count\n");
		return 2;
	}

	/* The harness waits for the end of the command: set a time limit. */
	alarm(120);
	t0 = now();
	for (i = 0; i < nproc; i++) {
		switch (fork()) {
		case -1:
			perror("fork");
			return 1;
		case 0:
			if ((fd = open(strcmp(op, "readbig") == 0 ?
			    "/usr/lib/libc.so" : "/etc/passwd", O_RDONLY)) < 0) {
				perror("open");
				_exit(1);
			}
			for (j = 0; j < calls; j++) {
				if (call(op, fd) != 0) {
					perror(op);
					_exit(1);
				}
			}
			_exit(0);
		}
	}
	for (i = 0; i < nproc; i++) {
		if (wait(&status) < 0 || !WIFEXITED(status) ||
		    WEXITSTATUS(status) != 0)
			failed = 1;
	}
	t = now() - t0;
	printf("%s n=%d %.2f us/call wall %.3f s\n", op, nproc,
	    t * 1e6 / calls, t);
	return failed;
}
