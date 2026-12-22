/*
 * The disk driver vnd keeps a disk in a file: for each block it calls VFS. The
 * processes that wait for a file system on such a disk each keep a worker thread
 * of VFS. VFS must always have a worker for vnd, else no process continues.
 *
 * vfs_nested.sh puts a disk in a file that is on a different disk in a file:
 * two instances of vnd must call VFS at the same time, because the first call
 * ends only after the second call. This program makes many processes wait for
 * the two file systems.
 *
 * Usage: vfs_nested SECONDS DIR1 PROCS1 DIR2 PROCS2
 */
#include <sys/wait.h>
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static void
work(const char *dir, int id, time_t end)
{
	static char buf[65536];
	char name[256];
	int fd, i;

	snprintf(name, sizeof(name), "%s/f%d", dir, id);
	do {
		if ((fd = open(name, O_CREAT | O_TRUNC | O_RDWR, 0644)) < 0)
			err(1, "create %s", name);
		for (i = 0; i < 4; i++)
			if (write(fd, buf, sizeof(buf)) != sizeof(buf))
				err(1, "write %s", name);
		if (fsync(fd) != 0 || close(fd) != 0 || unlink(name) != 0)
			err(1, "%s", name);
	} while (time(NULL) < end);
	_exit(0);
}

int
main(int argc, char **argv)
{
	time_t end;
	int a, i, st, n = 0, bad = 0;

	if (argc < 4)
		errx(1, "usage: vfs_nested SECONDS DIR PROCS ...");
	end = time(NULL) + atoi(argv[1]);
	for (a = 2; a + 1 < argc; a += 2)
		for (i = 0; i < atoi(argv[a + 1]); i++, n++)
			switch (fork()) {
			case -1:
				err(1, "fork");
			case 0:
				work(argv[a], i, end);
			}
	while (n-- > 0)
		if (wait(&st) < 0 || st != 0)
			bad = 1;
	printf(bad ? "FAIL: a process stopped\n" : "ok\n");
	return bad;
}
