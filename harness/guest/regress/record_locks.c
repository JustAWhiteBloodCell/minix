/*
 * POSIX record locks (fcntl F_SETLK, F_GETLK) as SQLite uses them: many
 * locks at a time, a write lock that becomes a read lock, and an unlock
 * that removes only the locks of the caller.
 *
 * Root cause: the lock table of VFS had 8 slots for the whole system, and
 * a new lock of a process did not replace the locks of the same process
 * in its region; an unlock removed the locks of all processes in the
 * region. FreeBSD Firefox (SQLite) got ENOLCK and "database is locked".
 */
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define PATH	"/tmp/record_locks.dat"
#define MANY	100

static int failures;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s (errno %d)\n", what, errno);
		failures++;
	}
}

static int
lock(int fd, int cmd, short type, off_t start, off_t len)
{
	struct flock fl;

	memset(&fl, 0, sizeof(fl));
	fl.l_type = type;
	fl.l_whence = SEEK_SET;
	fl.l_start = start;
	fl.l_len = len;
	return fcntl(fd, cmd, &fl);
}

/* Run 'fn' in a child with its own descriptor; return its exit status. */
static int
in_child(int (*fn)(int))
{
	pid_t pid;
	int status, fd;

	if ((pid = fork()) == 0) {
		fd = open(PATH, O_RDWR);
		_exit(fd < 0 ? 100 : fn(fd));
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
		return -1;
	return WEXITSTATUS(status);
}

/* A read lock on bytes 0 to 9: 0 if the call succeeds. */
static int
child_read_lock(int fd)
{
	return lock(fd, F_SETLK, F_RDLCK, 0, 10) == 0 ? 0 : 1;
}

/* An unlock of bytes 20 to 29, then a write lock there: 0 if the write
 * lock fails with EAGAIN, as the lock of the parent stays.
 */
static int
child_unlock_other(int fd)
{
	struct flock fl;

	if (lock(fd, F_SETLK, F_UNLCK, 20, 10) != 0)
		return 2;
	if (lock(fd, F_SETLK, F_WRLCK, 20, 10) == 0 || errno != EAGAIN)
		return 1;
	memset(&fl, 0, sizeof(fl));
	fl.l_type = F_WRLCK;
	fl.l_whence = SEEK_SET;
	fl.l_start = 20;
	fl.l_len = 10;
	if (fcntl(fd, F_GETLK, &fl) != 0 || fl.l_type != F_WRLCK ||
	    fl.l_start != 20 || fl.l_len != 10 || fl.l_pid != getppid())
		return 3;
	return 0;
}

int
main(void)
{
	int fd, i, ok;

	alarm(60);
	if ((fd = open(PATH, O_CREAT | O_TRUNC | O_RDWR, 0644)) < 0) {
		printf("FAIL: create %s\n", PATH);
		return 1;
	}

	/* Many locks of one process on separate bytes. */
	for (i = 0, ok = 1; i < MANY && ok; i++)
		ok = lock(fd, F_SETLK, F_WRLCK, 1000 + 2 * i, 1) == 0;
	check(ok, "100 locks on separate bytes");
	check(lock(fd, F_SETLK, F_UNLCK, 1000, 2 * MANY) == 0,
	    "unlock of the 100 locks");

	/* A write lock becomes a read lock: a different process can then
	 * get a read lock.
	 */
	check(lock(fd, F_SETLK, F_WRLCK, 0, 10) == 0, "write lock");
	check(in_child(child_read_lock) == 1,
	    "a read lock of a different process fails on a write lock");
	check(lock(fd, F_SETLK, F_RDLCK, 0, 10) == 0,
	    "the write lock becomes a read lock");
	check(in_child(child_read_lock) == 0,
	    "a read lock of a different process after the downgrade");

	/* A write lock in the middle of a read lock of the same process. */
	check(lock(fd, F_SETLK, F_WRLCK, 4, 2) == 0 &&
	    lock(fd, F_SETLK, F_UNLCK, 0, 10) == 0,
	    "a write lock in the middle of a read lock, then unlock");
	check(in_child(child_read_lock) == 0, "the region is free");

	/* An unlock of a different process does not remove the lock. */
	check(lock(fd, F_SETLK, F_WRLCK, 20, 10) == 0, "write lock 20-29");
	i = in_child(child_unlock_other);
	check(i == 0, "an unlock of a different process keeps the lock");
	if (i != 0)
		printf("child status %d\n", i);

	close(fd);
	unlink(PATH);
	printf("record_locks: %s\n", failures ? "FAIL" : "PASS");
	return failures ? 1 : 0;
}
