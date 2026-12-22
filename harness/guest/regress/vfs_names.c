/*
 * Calls with a path name that VFS runs at the same time on several CPUs (the
 * shared mode of the VFS lock, docs/lock-removal.md) must keep the vnodes, the
 * file sizes and the reference counts of the file system correct.
 *
 * The file system replies to a lookup before VFS has a vnode for the file. If
 * another process opens, extends and closes the file in the meantime, the size
 * in the reply is old. A vnode with this size gives the wrong end of the file,
 * and the next write with O_APPEND goes to the wrong position. VFS then gets
 * the attributes again (use_vnode() in minix/servers/vfs/vnode.c).
 *
 * The program does these checks:
 *   size   one process for each file adds one byte with open, write and close,
 *          and tests the size after each open. PROCS other processes open,
 *          stat and close the files. No size can be too small, and no byte can
 *          be lost.
 *   same   PROCS processes open, stat and close the same files. The
 *          descriptor and the path must give the inode of the file.
 *   refs   after the checks and the unlink of all files, the file system has
 *          the same number of free inodes as before: VFS gave back each
 *          reference.
 *
 * Usage: vfs_names
 */
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>

#include <err.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define PROCS		6
#define FILES		2
#define BYTES		1000
#define ROUNDS		1000
#define TIME_LIMIT	60	/* seconds for one check */

static char names[FILES][32];
static ino_t inodes[FILES];

static off_t
get_size(const char *name)
{
	struct stat st;

	if (stat(name, &st) != 0)
		err(1, "stat %s", name);
	return st.st_size;
}

/* Add bytes to the file 'f'. Return the exit status. */
static int
add_bytes(int f)
{
	off_t end;
	int fd, i;

	for (i = 0; i < BYTES; i++) {
		if ((fd = open(names[f], O_WRONLY | O_APPEND)) < 0)
			return 2;
		if ((end = lseek(fd, 0, SEEK_END)) != i) {
			printf("FAIL: size: the end of the file is %ld, "
			    "not %d\n", (long) end, i);
			return 1;
		}
		if (write(fd, "x", 1) != 1 || close(fd) != 0)
			return 3;
	}
	return 0;
}

/* Open and close the files until a signal comes. */
static int
look(int proc)
{
	off_t end, last[FILES] = { 0 };
	int fd, f, i;

	for (i = proc;; i++) {
		f = i % FILES;
		if ((fd = open(names[f], O_RDONLY)) < 0)
			return 2;
		if ((end = lseek(fd, 0, SEEK_END)) < last[f]) {
			printf("FAIL: size: the end of the file goes from "
			    "%ld to %ld\n", (long) last[f], (long) end);
			return 1;
		}
		last[f] = end;
		if (close(fd) != 0)
			return 3;
		if (get_size(names[f]) < end) {
			printf("FAIL: size: stat gives less than %ld\n",
			    (long) end);
			return 1;
		}
	}
}

static int
use_same(int proc)
{
	struct stat st;
	int fd, f, i;

	for (i = 0; i < ROUNDS; i++) {
		f = (i / 8 + proc / 3) % FILES;
		if ((fd = open(names[f], O_RDONLY)) < 0)
			return 2;
		if (fstat(fd, &st) != 0 || st.st_ino != inodes[f] ||
		    st.st_nlink != 1)
			return 4;
		if (close(fd) != 0)
			return 3;
		if (stat(names[f], &st) != 0 || st.st_ino != inodes[f])
			return 5;
		if (access(names[f], R_OK) != 0)
			return 6;
	}
	return 0;
}

static pid_t
start(int (*func)(int), int arg)
{
	pid_t pid;

	fflush(stdout);
	if ((pid = fork()) < 0)
		err(1, "fork");
	if (pid == 0) {
		int r;

		alarm(TIME_LIMIT);
		r = func(arg);
		fflush(stdout);
		_exit(r);
	}
	return pid;
}

/* Wait for a process. A process that 'stop' ends is correct. */
static int
end(const char *check, pid_t pid, int stop)
{
	int st;

	if (stop)
		(void) kill(pid, SIGTERM);
	if (waitpid(pid, &st, 0) != pid)
		err(1, "waitpid");
	if (st == 0 || (stop && WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM))
		return 0;
	printf("FAIL: %s: a process ended with status 0x%x\n", check, st);
	return 1;
}

int
main(void)
{
	struct statvfs before, after;
	struct stat st;
	pid_t looks[PROCS], adds[FILES];
	int f, fd, i, fails = 0;

	if (statvfs(".", &before) != 0)
		err(1, "statvfs");
	for (f = 0; f < FILES; f++) {
		snprintf(names[f], sizeof(names[f]), "vfs_names.%d.%d",
		    (int) getpid(), f);
		if ((fd = open(names[f], O_CREAT | O_EXCL | O_RDWR, 0600)) < 0 ||
		    fstat(fd, &st) != 0 || close(fd) != 0)
			err(1, "create %s", names[f]);
		inodes[f] = st.st_ino;
	}

	for (i = 0; i < PROCS; i++)
		looks[i] = start(look, i);
	for (f = 0; f < FILES; f++)
		adds[f] = start(add_bytes, f);
	for (f = 0; f < FILES; f++)
		fails += end("size", adds[f], 0);
	for (i = 0; i < PROCS; i++)
		fails += end("size", looks[i], 1);
	for (f = 0; f < FILES; f++) {
		if (get_size(names[f]) != BYTES) {
			printf("FAIL: size: file %d has %ld bytes, not %d\n",
			    f, (long) get_size(names[f]), BYTES);
			fails++;
		}
	}

	for (i = 0; i < PROCS; i++)
		looks[i] = start(use_same, i);
	for (i = 0; i < PROCS; i++)
		fails += end("same", looks[i], 0);

	for (f = 0; f < FILES; f++)
		if (unlink(names[f]) != 0)
			err(1, "unlink");
	if (statvfs(".", &after) != 0)
		err(1, "statvfs");
	if (after.f_ffree != before.f_ffree) {
		printf("FAIL: refs: %ld free inodes before, %ld after\n",
		    (long) before.f_ffree, (long) after.f_ffree);
		fails++;
	}

	if (fails == 0)
		printf("ok: size, same, refs with %d processes\n", PROCS);
	return fails != 0;
}
