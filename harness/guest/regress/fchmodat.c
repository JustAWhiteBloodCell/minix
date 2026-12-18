/*
 * fchmodat(2) is in libc. The libc++ filesystem library uses it for
 * std::filesystem::permissions.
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
	errno = 0;
	check(fchmodat(AT_FDCWD, link, 0600, AT_SYMLINK_NOFOLLOW) == -1 &&
	    errno == EOPNOTSUPP && mode_of(file) == 0644,
	    "AT_SYMLINK_NOFOLLOW refuses a symbolic link");
	errno = 0;
	check(fchmodat(AT_FDCWD, file, 0600, 0x4000) == -1 && errno == EINVAL,
	    "an unknown flag gives EINVAL");

	close(fd);
	unlink(link);
	unlink(file);
	return fail;
}
