/*
 * The *at calls (openat, fstatat, unlinkat, ...) start a relative path in the
 * directory of a file descriptor.
 *
 * Root cause of the issue: VFS started each relative path in the working
 * directory of the process, and had no call that starts a lookup in the
 * directory of an open file descriptor. libc thus had no openat(2),
 * fstatat(2), unlinkat(2), mkdirat(2) and the other *at calls, and
 * utimensat(2) and fchmodat(2) gave EINVAL for such a path. OpenRC uses
 * these calls for all its state files.
 *
 * The check makes the same names in the working directory and in the
 * directories of the descriptors, and examines that each call uses the
 * directory of its descriptor.
 */
#include <sys/stat.h>
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TOP	"/tmp/at_calls"

static int fail;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s (errno %d)\n", what, errno);
		fail = 1;
	}
}

static void
put(const char *path, const char *text)
{
	FILE *f;

	if ((f = fopen(path, "w")) == NULL) {
		perror(path);
		exit(1);
	}
	fputs(text, f);
	fclose(f);
}

/* Give the first byte of the file 'name' in the directory 'dfd'. */
static int
first_byte(int dfd, const char *name)
{
	char c;
	int fd, r;

	if ((fd = openat(dfd, name, O_RDONLY)) < 0)
		return -1;
	r = (read(fd, &c, 1) == 1) ? c : -1;
	close(fd);
	return r;
}

static int
exists(const char *path)
{
	struct stat st;

	return lstat(path, &st) == 0;
}

int
main(void)
{
	struct stat st, st2;
	struct timespec ts[2];
	char buf[64];
	DIR *dir;
	struct dirent *de;
	ssize_t n;
	int a, b, fd, file_fd, found, status;
	pid_t pid;

	alarm(20);
	if (system("rm -rf " TOP) != 0 || mkdir(TOP, 0755) != 0 ||
	    mkdir(TOP "/a", 0755) != 0 || mkdir(TOP "/b", 0755) != 0) {
		perror("setup");
		return 1;
	}
	/* The same name in the working directory and in the directories. */
	put(TOP "/f", "w");
	put(TOP "/a/f", "a");
	put(TOP "/b/f", "b");
	if (chdir(TOP) != 0 || (a = open("a", O_RDONLY | O_DIRECTORY)) < 0 ||
	    (b = open("b", O_RDONLY | O_DIRECTORY)) < 0 ||
	    (file_fd = open("f", O_RDONLY)) < 0) {
		perror("setup");
		return 1;
	}

	/* openat */
	check(first_byte(a, "f") == 'a', "openat opens the file in the "
	    "directory of the descriptor");
	check(first_byte(AT_FDCWD, "f") == 'w', "openat(AT_FDCWD) opens the "
	    "file in the working directory");
	check(first_byte(-1, TOP "/b/f") == 'b', "openat with an absolute "
	    "path ignores the descriptor");
	errno = 0;
	check(openat(file_fd, "f", O_RDONLY) == -1 && errno == ENOTDIR,
	    "openat with a descriptor of a file gives ENOTDIR");
	errno = 0;
	check(openat(-1, "f", O_RDONLY) == -1 && errno == EBADF,
	    "openat with a bad descriptor gives EBADF");
	fd = openat(a, "new", O_WRONLY | O_CREAT | O_EXCL, 0640);
	check(fd >= 0 && exists(TOP "/a/new") && !exists(TOP "/new"),
	    "openat with O_CREAT makes the file in the directory");
	if (fd >= 0)
		close(fd);
	check(openat(a, "../b/f", O_RDONLY) >= 0, "openat resolves '..' "
	    "from the directory");

	/* fstatat */
	check(fstatat(a, "f", &st, 0) == 0 && stat(TOP "/a/f", &st2) == 0 &&
	    st.st_ino == st2.st_ino, "fstatat gives the file in the directory");
	check(symlinkat("f", a, "l") == 0, "symlinkat makes the link in the "
	    "directory");
	check(readlink(TOP "/a/l", buf, sizeof(buf)) == 1 && buf[0] == 'f',
	    "symlinkat stores the target");
	check(fstatat(a, "l", &st, AT_SYMLINK_NOFOLLOW) == 0 &&
	    S_ISLNK(st.st_mode), "fstatat with AT_SYMLINK_NOFOLLOW gives the "
	    "link");
	check(fstatat(a, "l", &st, 0) == 0 && st.st_ino == st2.st_ino,
	    "fstatat follows a relative link from the directory");

	/* readlinkat */
	memset(buf, 0, sizeof(buf));
	n = readlinkat(a, "l", buf, sizeof(buf));
	check(n == 1 && buf[0] == 'f', "readlinkat reads the link in the "
	    "directory");

	/* faccessat */
	check(faccessat(a, "new", R_OK, 0) == 0, "faccessat finds the file");
	check(faccessat(b, "new", F_OK, 0) == -1 && errno == ENOENT,
	    "faccessat does not use the working directory");
	check(faccessat(a, "new", R_OK, AT_EACCESS) == 0, "faccessat accepts "
	    "AT_EACCESS");

	/* mkdirat, mkfifoat, unlinkat */
	check(mkdirat(a, "d", 0755) == 0 && exists(TOP "/a/d") &&
	    !exists(TOP "/d"), "mkdirat makes the directory in the directory");
	check(mkfifoat(a, "p", 0600) == 0 && stat(TOP "/a/p", &st) == 0 &&
	    S_ISFIFO(st.st_mode), "mkfifoat makes the FIFO in the directory");
	check(unlinkat(a, "p", 0) == 0 && !exists(TOP "/a/p"),
	    "unlinkat removes the file in the directory");
	errno = 0;
	check(unlinkat(a, "d", 0) == -1, "unlinkat without AT_REMOVEDIR does "
	    "not remove a directory");
	check(unlinkat(a, "d", AT_REMOVEDIR) == 0 && !exists(TOP "/a/d"),
	    "unlinkat with AT_REMOVEDIR removes the directory");

	/* renameat between two directories */
	check(renameat(a, "new", b, "moved") == 0 && !exists(TOP "/a/new") &&
	    exists(TOP "/b/moved") && !exists(TOP "/moved"),
	    "renameat moves the file between the two directories");

	/* linkat */
	check(linkat(b, "moved", a, "hard", 0) == 0 &&
	    stat(TOP "/a/hard", &st) == 0 && stat(TOP "/b/moved", &st2) == 0 &&
	    st.st_ino == st2.st_ino, "linkat links between the directories");
	check(linkat(a, "l", a, "lnk_nofollow", 0) == 0 &&
	    lstat(TOP "/a/lnk_nofollow", &st) == 0 && S_ISLNK(st.st_mode),
	    "linkat without AT_SYMLINK_FOLLOW links the symbolic link");
	check(linkat(a, "l", a, "lnk_follow", AT_SYMLINK_FOLLOW) == 0 &&
	    lstat(TOP "/a/lnk_follow", &st) == 0 && S_ISREG(st.st_mode),
	    "linkat with AT_SYMLINK_FOLLOW links the target");

	/* fchmodat, fchownat, utimensat */
	check(fchmodat(a, "f", 0604, 0) == 0 && stat(TOP "/a/f", &st) == 0 &&
	    (st.st_mode & 0777) == 0604 && stat(TOP "/f", &st) == 0 &&
	    (st.st_mode & 0777) != 0604, "fchmodat changes the file in the "
	    "directory");
	check(fchownat(a, "f", 2, 2, 0) == 0 && stat(TOP "/a/f", &st) == 0 &&
	    st.st_uid == 2, "fchownat changes the file in the directory");
	ts[0].tv_sec = ts[1].tv_sec = 1000000;
	ts[0].tv_nsec = ts[1].tv_nsec = 0;
	check(utimensat(a, "f", ts, 0) == 0 && stat(TOP "/a/f", &st) == 0 &&
	    st.st_mtime == 1000000, "utimensat changes the file in the "
	    "directory");

	/* O_CREAT through a dangling relative link in the directory makes
	 * the target in that directory. */
	check(symlinkat("target", a, "dangling") == 0, "setup of a dangling "
	    "link");
	fd = openat(a, "dangling", O_WRONLY | O_CREAT, 0600);
	check(fd >= 0 && exists(TOP "/a/target") && !exists(TOP "/target"),
	    "O_CREAT through a dangling link makes the target in the "
	    "directory");
	if (fd >= 0)
		close(fd);

	/* fdopendir */
	fd = openat(b, ".", O_RDONLY | O_DIRECTORY);
	found = 0;
	if (fd >= 0 && (dir = fdopendir(fd)) != NULL) {
		while ((de = readdir(dir)) != NULL)
			if (strcmp(de->d_name, "moved") == 0)
				found = 1;
		closedir(dir);
	}
	check(found, "fdopendir reads the directory of openat");

	/* The lookup needs search permission on the start directory. */
	if (chmod(TOP "/b", 0600) != 0) {
		perror("chmod");
		return 1;
	}
	if ((pid = fork()) == 0) {
		if (setuid(2) != 0)
			_exit(2);
		errno = 0;
		_exit(openat(b, "f", O_RDONLY) == -1 && errno == EACCES ? 0 :
		    1);
	}
	check(pid > 0 && waitpid(pid, &status, 0) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "openat needs search permission on the directory");
	chmod(TOP "/b", 0755);

	close(a);
	close(b);
	close(file_fd);
	chdir("/");
	system("rm -rf " TOP);
	if (!fail)
		printf("at_calls: all checks passed\n");
	return fail;
}
