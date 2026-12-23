/*
 * open(2) obeys O_DIRECTORY and O_NOFOLLOW, and lchown(2) and fchownat(2) with
 * AT_SYMLINK_NOFOLLOW change the owner of a symbolic link.
 *
 * Root cause of the issues:
 * - VFS did not examine O_DIRECTORY and O_NOFOLLOW. An open of a regular file
 *   with O_DIRECTORY thus succeeded. "pkg create -M FILE" uses this open to
 *   find out if FILE is a directory. An open with O_NOFOLLOW followed the
 *   link, thus it was no protection against a link that another user made.
 * - The chown request had no flag for a symbolic link. lchown(2) did nothing
 *   for a link and reported success, and fchownat(2) gave EOPNOTSUPP. pkg(8)
 *   thus could not install a package that contains a symbolic link.
 */
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define TOP	"/tmp/open_types"

static int fail;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s (errno %d)\n", what, errno);
		fail = 1;
	}
}

/* Examine that the open fails with the error, or succeeds if it is 0. */
static void
check_open(const char *path, int flags, int error, const char *what)
{
	int fd;

	errno = 0;
	fd = open(path, flags, 0600);
	check(error == 0 ? fd >= 0 : fd < 0 && errno == error, what);
	if (fd >= 0)
		close(fd);
}

static int
owner_is(const char *path, uid_t uid, gid_t gid)
{
	struct stat st;

	return lstat(path, &st) == 0 && st.st_uid == uid && st.st_gid == gid;
}

int
main(void)
{
	struct stat st;
	pid_t pid;
	int fd, status;

	alarm(60);
	system("rm -rf " TOP);
	if (mkdir(TOP, 0755) != 0 || chdir(TOP) != 0 || mkdir("d", 0755) != 0 ||
	    (fd = open("f", O_WRONLY | O_CREAT, 0644)) < 0 ||
	    write(fd, "data", 4) != 4 || close(fd) != 0 ||
	    symlink("f", "lf") != 0 || symlink("d", "ld") != 0 ||
	    symlink("none", "dangling") != 0) {
		perror("setup");
		return 1;
	}

	check_open("d", O_RDONLY | O_DIRECTORY, 0, "O_DIRECTORY, directory");
	check_open("ld", O_RDONLY | O_DIRECTORY, 0,
	    "O_DIRECTORY, link to a directory");
	check_open("f", O_RDONLY | O_DIRECTORY, ENOTDIR,
	    "O_DIRECTORY, regular file");
	check_open("/dev/null", O_RDONLY | O_DIRECTORY, ENOTDIR,
	    "O_DIRECTORY, device");
	check_open("f", O_WRONLY | O_TRUNC | O_DIRECTORY, ENOTDIR,
	    "O_DIRECTORY with O_TRUNC, regular file");
	check(stat("f", &st) == 0 && st.st_size == 4,
	    "an open that fails does not truncate the file");
	check_open("new", O_WRONLY | O_CREAT | O_DIRECTORY, EINVAL,
	    "O_DIRECTORY with O_CREAT");
	check(access("new", F_OK) != 0, "the open with O_CREAT and "
	    "O_DIRECTORY makes no file");

	check_open("f", O_RDONLY | O_NOFOLLOW, 0, "O_NOFOLLOW, regular file");
	check_open("lf", O_RDONLY, 0, "link without O_NOFOLLOW");
	check_open("lf", O_RDONLY | O_NOFOLLOW, EFTYPE, "O_NOFOLLOW, link");
	check_open("ld/.", O_RDONLY | O_NOFOLLOW, 0,
	    "O_NOFOLLOW, link that is not the last component");
	check_open("lf", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, EFTYPE,
	    "O_NOFOLLOW with O_CREAT, link");
	check(stat("f", &st) == 0 && st.st_size == 4,
	    "O_NOFOLLOW protects the target of the link");
	check_open("dangling", O_WRONLY | O_CREAT | O_NOFOLLOW, EFTYPE,
	    "O_NOFOLLOW with O_CREAT, dangling link");
	check(access("none", F_OK) != 0,
	    "O_NOFOLLOW makes no target of a dangling link");
	check_open("new", O_WRONLY | O_CREAT | O_NOFOLLOW, 0,
	    "O_NOFOLLOW with O_CREAT, new file");
	check_open("f", O_WRONLY | O_CREAT | O_EXCL, EEXIST,
	    "O_EXCL, file that exists");

	check(lchown("lf", 3, 4) == 0 && owner_is("lf", 3, 4),
	    "lchown changes the link");
	check(owner_is("f", 0, st.st_gid), "lchown keeps the target");
	check(lchown("lf", -1, 5) == 0 && owner_is("lf", 3, 5),
	    "lchown with -1 keeps the owner");
	check(fchownat(AT_FDCWD, "ld", 6, 7, AT_SYMLINK_NOFOLLOW) == 0 &&
	    owner_is("ld", 6, 7) && owner_is("d", 0, st.st_gid),
	    "fchownat with AT_SYMLINK_NOFOLLOW changes the link");
	check(lchown("dangling", 3, 4) == 0 && owner_is("dangling", 3, 4),
	    "lchown changes a dangling link");
	check(chown("lf", 8, 9) == 0 && owner_is("f", 8, 9) &&
	    owner_is("lf", 3, 5), "chown changes the target");
	check(fchownat(AT_FDCWD, "f", 1, 1, 0x40000000) == -1 &&
	    errno == EINVAL, "fchownat refuses an unknown flag");

	if ((pid = fork()) == 0) {
		if (setgid(99) != 0 || setuid(99) != 0)
			_exit(2);
		_exit(lchown("lf", 99, 99) == -1 && errno == EPERM ? 0 : 1);
	}
	check(pid > 0 && waitpid(pid, &status, 0) == pid && status == 0,
	    "lchown of the link of another user gives EPERM");

	chdir("/");
	system("rm -rf " TOP);
	if (!fail)
		printf("open_types: OK\n");
	return fail;
}
