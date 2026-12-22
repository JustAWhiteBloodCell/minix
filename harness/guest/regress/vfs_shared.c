/*
 * Check that calls to VFS that run at the same time on several CPUs keep the
 * state that the processes share.
 *
 * VFS runs read, write, lseek, close, fstat, fcntl and getdents in shared
 * mode: the threads of VFS do these calls at the same time (threads.h). The
 * calls change the open file (its position and its count) and the lock of the
 * vnode. A change without a lock or without an atomic operation gets lost when
 * two threads do it at the same time. A lost position gives records that
 * overwrite others, a lost count closes a file that a process uses, and a lost
 * reader of the vnode lock stops the next writer or gives it the lock too
 * early.
 *
 * The program does these checks, each with PROCS processes at a time:
 *   write  all processes write records through one open file. Each record must
 *          be in the file exactly one time.
 *   dup    all processes duplicate and close descriptors of one open file and
 *          read from it. The open file must stay usable, and the write end of
 *          a pipe must give the end of file after the last close.
 *   lock   processes read a file through their own open files, and get the
 *          flags of these open files, while another process writes to the
 *          file. All must end.
 *   table  the threads of one process duplicate and close descriptors. No two
 *          threads can get the same descriptor.
 *
 * Usage: vfs_shared
 */
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <err.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PROCS		8
#define RECORDS		2000
#define ROUNDS		4000
#define THREADS		4
#define FLAG_CALLS	50
#define TIME_LIMIT	120	/* seconds for one check */

struct record {
	int r_proc;
	int r_num;
	char r_fill[56];
};

static int failures;

static void
fail(const char *check, const char *text)
{
	printf("FAIL: %s: %s\n", check, text);
	failures++;
}

/* Run 'func' in PROCS processes. Each must end with status 0. */
static void
run(const char *check, void (*func)(int, int), int fd)
{
	char text[80];
	int i, status;

	fflush(stdout);
	for (i = 0; i < PROCS; i++) {
		switch (fork()) {
		case -1:
			err(1, "fork");
		case 0:
			alarm(TIME_LIMIT);
			func(i, fd);
			_exit(0);
		}
	}
	for (i = 0; i < PROCS; i++) {
		if (wait(&status) < 0)
			err(1, "wait");
		if (status != 0) {
			snprintf(text, sizeof(text),
			    "a process ended with status 0x%x", status);
			fail(check, text);
		}
	}
}

static void
write_records(int proc, int fd)
{
	struct record r;

	memset(&r, 0, sizeof(r));
	r.r_proc = proc;
	for (r.r_num = 0; r.r_num < RECORDS; r.r_num++)
		if (write(fd, &r, sizeof(r)) != sizeof(r))
			_exit(1);
}

static void
check_write(const char *path)
{
	static char seen[PROCS][RECORDS];
	struct record r;
	int fd, n = 0, bad = 0;
	char text[80];

	if ((fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600)) < 0)
		err(1, "%s", path);
	run("write", write_records, fd);
	if (lseek(fd, 0, SEEK_SET) != 0)
		err(1, "lseek");
	while (read(fd, &r, sizeof(r)) == sizeof(r)) {
		n++;
		if (r.r_proc < 0 || r.r_proc >= PROCS || r.r_num < 0 ||
		    r.r_num >= RECORDS || seen[r.r_proc][r.r_num]++)
			bad++;
	}
	if (n != PROCS * RECORDS || bad != 0) {
		snprintf(text, sizeof(text), "%d records of %d, %d bad", n,
		    PROCS * RECORDS, bad);
		fail("write", text);
	}
	close(fd);
}

static void
dup_close(int proc, int fd)
{
	struct stat sb;
	int i, d;

	for (i = 0; i < ROUNDS; i++) {
		if ((d = fcntl(fd, F_DUPFD, 10 + proc)) < 0)
			_exit(1);
		if (fstat(d, &sb) != 0)
			_exit(2);
		if (S_ISREG(sb.st_mode) && lseek(d, 0, SEEK_CUR) < 0)
			_exit(3);
		if (close(d) != 0)
			_exit(4);
	}
	/* The last closes of the processes come at the same time. */
	if (close(fd) != 0)
		_exit(5);
}

static void
check_dup(const char *path)
{
	char buf[sizeof(struct record)];
	int fd, p[2];

	if ((fd = open(path, O_RDONLY)) < 0)
		err(1, "%s", path);
	run("dup", dup_close, fd);
	if (lseek(fd, 0, SEEK_SET) != 0 ||
	    read(fd, buf, sizeof(buf)) != sizeof(buf))
		fail("dup", "the open file is not usable after the closes");
	if (close(fd) != 0)
		fail("dup", "the last close failed");

	if (pipe(p) != 0)
		err(1, "pipe");
	run("dup", dup_close, p[1]);
	close(p[1]);
	alarm(TIME_LIMIT);
	if (read(p[0], buf, 1) != 0)
		fail("dup", "no end of file after the last close of a pipe");
	alarm(0);
	close(p[0]);
}

static const char *lock_path;

static void
read_or_write(int proc, int fd)
{
	char buf[512];
	int i, k, own;

	(void)fd;
	memset(buf, 0, sizeof(buf));
	own = open(lock_path, proc == 0 ? O_WRONLY : O_RDONLY);
	if (own < 0)
		_exit(1);
	for (i = 0; i < ROUNDS; i++) {
		/* F_GETFL only takes and releases the lock of the vnode: these
		 * calls meet in the code of the lock.
		 */
		for (k = 0; k < FLAG_CALLS && proc != 0; k++)
			if (fcntl(own, F_GETFL) < 0)
				_exit(5);
		if (lseek(own, (i % 16) * sizeof(buf), SEEK_SET) < 0)
			_exit(2);
		if (proc == 0) {
			if (write(own, buf, sizeof(buf)) != sizeof(buf))
				_exit(3);
		} else if (read(own, buf, sizeof(buf)) != sizeof(buf))
			_exit(4);
	}
}

static int table_fd;

static void *
table_thread(void *arg)
{
	struct stat sb;
	int i, d;

	(void)arg;
	for (i = 0; i < ROUNDS; i++) {
		if ((d = fcntl(table_fd, F_DUPFD, 3)) < 0)
			return "F_DUPFD failed";
		if (fstat(d, &sb) != 0)
			return "fstat of the new descriptor failed";
		if (close(d) != 0)
			return "another thread closed the new descriptor";
	}
	return NULL;
}

static void
check_table(const char *path)
{
	pthread_t t[THREADS];
	void *text;
	int i;

	if ((table_fd = open(path, O_RDONLY)) < 0)
		err(1, "%s", path);
	alarm(TIME_LIMIT);
	for (i = 0; i < THREADS; i++)
		if (pthread_create(&t[i], NULL, table_thread, NULL) != 0)
			errx(1, "pthread_create");
	for (i = 0; i < THREADS; i++) {
		pthread_join(t[i], &text);
		if (text != NULL)
			fail("table", text);
	}
	alarm(0);
	close(table_fd);
}

int
main(void)
{
	char path[] = "/tmp/vfs_shared.XXXXXX";
	int fd;

	if ((fd = mkstemp(path)) < 0)
		err(1, "mkstemp");
	close(fd);

	check_write(path);
	check_dup(path);
	lock_path = path;
	run("lock", read_or_write, -1);
	check_table(path);

	unlink(path);
	if (failures == 0)
		printf("ok: write, dup, lock, table with %d processes\n",
		    PROCS);
	return failures != 0;
}
