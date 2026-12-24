/*
 * flock(2) gives an exclusive lock on a descriptor that is open only for
 * reading, and a second open file of the same file cannot get the lock.
 *
 * Root cause: flock(2) of the C library made a POSIX record lock with
 * fcntl(2), and VFS gives EBADF for a write lock on a descriptor that is
 * not open for writing. pw(8) and pwd_mkdb(8) of FreeBSD lock the user
 * database with LOCK_EX on a descriptor that is open for reading, and the
 * scripts of FreeBSD packages could not add users.
 */
#include <sys/file.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#define PATH	"/tmp/flock_rdonly.dat"

static int failures;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s (errno %d)\n", what, errno);
		failures++;
	}
}

int
main(void)
{
	int fd, status;
	pid_t pid;

	alarm(30);
	if ((fd = open(PATH, O_CREAT | O_TRUNC | O_RDWR, 0644)) < 0) {
		printf("FAIL: create %s\n", PATH);
		return 1;
	}
	close(fd);
	fd = open(PATH, O_RDONLY);
	check(fd >= 0, "open for reading");
	check(flock(fd, LOCK_EX | LOCK_NB) == 0,
	    "LOCK_EX on a descriptor open for reading");
	if ((pid = fork()) == 0) {
		int fd2 = open(PATH, O_RDONLY);

		_exit(fd2 >= 0 && flock(fd2, LOCK_EX | LOCK_NB) == -1 &&
		    errno == EWOULDBLOCK ? 0 : 1);
	}
	check(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0, "a second process does not get the lock");
	check(flock(fd, LOCK_UN) == 0, "LOCK_UN");
	fd = open(PATH, O_WRONLY);
	check(fd >= 0 && flock(fd, LOCK_SH | LOCK_NB) == 0,
	    "LOCK_SH on a descriptor open for writing");
	unlink(PATH);
	if (failures == 0)
		printf("ok\n");
	return failures != 0;
}
