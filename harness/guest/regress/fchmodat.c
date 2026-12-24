/*
 * fchmodat(2) is in libc. The libc++ filesystem library uses it for
 * std::filesystem::permissions. fchmodat(2) with AT_SYMLINK_NOFOLLOW and
 * lchmod(2) change the mode of a symbolic link, not of its target.
 *
 * Root cause of the issue: the chmod request had no flag for a symbolic
 * link. libc thus gave EOPNOTSUPP for fchmodat(2) with AT_SYMLINK_NOFOLLOW
 * on a link, and lchmod(2) did nothing for a link and reported success.
 * pkg(8) expects ENOTSUP for a mode that it cannot set (EOPNOTSUPP and
 * ENOTSUP are different values in NetBSD), thus it could not install a
 * package that contains a symbolic link.
 */
#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

static int fail;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s (errno %d)\n", what, errno);
		fail = 1;
	}
}

static mode_t
mode_of(const char *path)
{
	struct stat st;

	return stat(path, &st) == 0 ? st.st_mode & 07777 : (mode_t)-1;
}

static mode_t
link_mode_of(const char *path)
{
	struct stat st;

	return lstat(path, &st) == 0 && S_ISLNK(st.st_mode) ?
	    st.st_mode & 07777 : (mode_t)-1;
}

int
main(void)
{
	const char *file = "/tmp/fchmodat.file", *link = "/tmp/fchmodat.link";
	int fd;

	unlink(file);
	unlink(link);
	if ((fd = open(file, O_RDWR | O_CREAT, 0600)) < 0 ||
	    symlink(file, link) != 0) {
		perror("setup");
		return 1;
	}

	check(fchmodat(AT_FDCWD, file, 0640, 0) == 0 && mode_of(file) == 0640,
	    "fchmodat(AT_FDCWD) changes the mode");
	check(fchmodat(fd, file, 0604, 0) == 0 && mode_of(file) == 0604,
	    "fchmodat with an absolute path ignores the descriptor");
	check(fchmodat(AT_FDCWD, file, 0600, AT_SYMLINK_NOFOLLOW) == 0 &&
	    mode_of(file) == 0600,
	    "AT_SYMLINK_NOFOLLOW changes the mode of a regular file");
	check(fchmodat(AT_FDCWD, link, 0644, 0) == 0 && mode_of(file) == 0644,
	    "fchmodat follows a symbolic link");
	check(fchmodat(AT_FDCWD, link, 0700, AT_SYMLINK_NOFOLLOW) == 0 &&
	    link_mode_of(link) == 0700 && mode_of(file) == 0644,
	    "AT_SYMLINK_NOFOLLOW changes the link and keeps the target");
	check(fchmodat(fd, "/tmp/fchmodat.link", 0750, AT_SYMLINK_NOFOLLOW) ==
	    0 && link_mode_of(link) == 0750 && mode_of(file) == 0644,
	    "AT_SYMLINK_NOFOLLOW with a descriptor changes the link");
	check(lchmod(link, 0755) == 0 && link_mode_of(link) == 0755 &&
	    mode_of(file) == 0644, "lchmod changes the link and keeps the target");
	check(lchmod(file, 0640) == 0 && mode_of(file) == 0640,
	    "lchmod changes a regular file");
	errno = 0;
	check(fchmodat(AT_FDCWD, file, 0600, 0x4000) == -1 && errno == EINVAL,
	    "an unknown flag gives EINVAL");

	close(fd);
	unlink(link);
	unlink(file);
	return fail;
}
