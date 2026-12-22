/*
 * Check that a file system can call VFS while threads of VFS wait for it.
 *
 * A thread of VFS sends a request to a file system with SENDREC, and the
 * kernel gives the reply of the file system to that thread. The messages of
 * all threads of VFS have the endpoint of VFS. procfs calls VFS with SENDREC
 * while it does a request for /proc/mounts or /proc/dmap. Root cause of the
 * issue: the kernel found the receiver of a message from the endpoints only.
 * It gave the call of procfs to the thread that waits for the reply of procfs,
 * and it gave the request of another thread of VFS to procfs as the reply to
 * the call. The kernel must not take a SENDREC as a reply (mini_send() and
 * mini_receive() in proc.c).
 *
 * PROCS processes read the two files at the same time. Each read must give the
 * same text as the first read.
 *
 * Usage: vfs_callback
 */
#include <sys/wait.h>

#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define PROCS		6
#define ROUNDS		500
#define TIME_LIMIT	120	/* seconds */

static const char *const files[] = { "/proc/mounts", "/proc/dmap" };
#define NFILES		2

static char first[NFILES][8192];

static ssize_t
get(const char *path, char *buf, size_t size)
{
	ssize_t r, n = 0;
	int fd;

	if ((fd = open(path, O_RDONLY)) < 0)
		return -1;
	while ((r = read(fd, buf + n, size - 1 - n)) > 0)
		n += r;
	close(fd);
	if (r < 0)
		return -1;
	buf[n] = '\0';
	return n;
}

static int
child(int proc)
{
	char buf[sizeof(first[0])];
	int i, f;

	for (i = 0; i < ROUNDS; i++) {
		f = (proc + i) % NFILES;
		if (get(files[f], buf, sizeof(buf)) < 0)
			return 1;
		if (strcmp(buf, first[f]) != 0)
			return 2;
	}
	return 0;
}

int
main(void)
{
	int i, status, failures = 0;

	for (i = 0; i < NFILES; i++)
		if (get(files[i], first[i], sizeof(first[i])) <= 0)
			err(1, "%s", files[i]);
	for (i = 0; i < PROCS; i++) {
		switch (fork()) {
		case -1:
			err(1, "fork");
		case 0:
			alarm(TIME_LIMIT);
			_exit(child(i));
		}
	}
	for (i = 0; i < PROCS; i++) {
		if (wait(&status) < 0)
			err(1, "wait");
		if (status != 0) {
			printf("FAIL: a process ended with status 0x%x (0x100: "
			    "a read failed, 0x200: a read gave other text)\n",
			    status);
			failures++;
		}
	}
	if (failures == 0)
		printf("ok: %d processes read %s and %s\n", PROCS, files[0],
		    files[1]);
	return failures != 0;
}
